/*
 * Copyright (C) 2025 Red Hat Inc.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "config.h"

#include "backends/meta-remote-platform-monitor.h"

#include "backends/meta-dbus-session-manager.h"
#include "backends/meta-dbus-session-watcher.h"
#include "backends/meta-monitor-private.h"
#include "backends/meta-remote-platform-session.h"
#include "backends/meta-stream-monitor.h"
#include "backends/meta-stream-source.h"
#include "backends/meta-stream-virtual.h"
#include "backends/meta-stream.h"
#include "backends/meta-virtual-monitor.h"

#define REMOTE_DESKTOP1_MONITOR_API_VERSION 1

typedef enum _CursorModes
{
  CURSOR_MODE_HIDDEN = 1,
  CURSOR_MODE_EMBEDDED = 2,
  CURSOR_MODE_METADATA = 3,
} CursorModes;

typedef enum _MonitorType
{
  MONITOR_TYPE_PHYSICAL = 0,
  MONITOR_TYPE_VIRTUAL = 1,
} MonitorType;

typedef struct _StreamData
{
  char *id;
} StreamData;

static GQuark stream_data_quark;

struct _MetaRemotePlatformMonitor
{
  MetaDBusFdoRemoteDesktop1MonitorSkeleton parent;

  MetaRemotePlatformSession *session;

  GDBusObjectSkeleton *object_skeleton;
  char *object_path;

  MetaMonitor *monitor;
  MetaVirtualMonitor *virtual_monitor;

  gboolean is_owned;

  uint64_t id_counter;
  GHashTable *pending_streams;
  GHashTable *streams;
};

static void meta_dbus_fdo_remote_desktop1_monitor_init_iface (MetaDBusFdoRemoteDesktop1MonitorIface *iface);

G_DEFINE_TYPE_WITH_CODE (MetaRemotePlatformMonitor,
                         meta_remote_platform_monitor,
                         META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_MONITOR_SKELETON,
                         G_IMPLEMENT_INTERFACE (META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_MONITOR,
                                                meta_dbus_fdo_remote_desktop1_monitor_init_iface))

static gboolean
check_permission (MetaRemotePlatformMonitor *monitor,
                  GDBusMethodInvocation     *invocation)
{
  const char *peer_name;

  peer_name = meta_remote_platform_session_get_peer_name (monitor->session);
  return g_strcmp0 (peer_name,
                    g_dbus_method_invocation_get_sender (invocation)) == 0;
}

static void
on_stream_ready (MetaStream                *stream,
                 MetaRemotePlatformMonitor *monitor)
{
  MetaDBusFdoRemoteDesktop1Monitor *skeleton =
    META_DBUS_FDO_REMOTE_DESKTOP1_MONITOR (monitor);
  StreamData *stream_data;
  GDBusMethodInvocation *invocation;
  MetaStreamSource *source;
  g_autofree char *stream_id = NULL;
  uint32_t node_id;
  GVariantBuilder options_builder;
  GVariant *options;

  stream_data = g_object_get_qdata (G_OBJECT (stream), stream_data_quark);

  if (!g_hash_table_steal_extended (monitor->pending_streams,
                                    stream_data->id,
                                    (gpointer *) &stream_id,
                                    (gpointer *) &invocation))
    return;

  source = meta_stream_get_source (stream);
  node_id = meta_stream_source_get_node_id (source);

  g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&options_builder, "{sv}",
                         "node-id", g_variant_new_uint32 (node_id));
  options = g_variant_builder_end (&options_builder);

  meta_dbus_fdo_remote_desktop1_monitor_complete_open_pipe_wire_stream (
    skeleton, invocation, stream_id, options);
}

static void
on_stream_closed (MetaStream                *stream,
                  MetaRemotePlatformMonitor *monitor)
{
}

static void
cancel_invocation (gpointer user_data)
{
  GDBusMethodInvocation *invocation = G_DBUS_METHOD_INVOCATION (user_data);

  g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                         G_DBUS_ERROR_FAILED,
                                         "Invocation cancelled");
}

static void
stream_data_free (StreamData *stream_data)
{
  g_free (stream_data->id);
  g_free (stream_data);
}

static gboolean
handle_open_pipe_wire_stream (MetaDBusFdoRemoteDesktop1Monitor *skeleton,
                              GDBusMethodInvocation            *invocation,
                              GVariant                         *arg_options)
{
  MetaRemotePlatformMonitor *monitor = META_REMOTE_PLATFORM_MONITOR (skeleton);
  MetaDbusSessionManager *session_manager =
    meta_remote_platform_session_get_session_manager (monitor->session);
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session_manager);
  g_autoptr (GError) error = NULL;
  g_autoptr (MetaStream) stream = NULL;
  uint32_t cursor_mode_value;
  MetaStreamCursorMode cursor_mode = META_STREAM_CURSOR_MODE_METADATA;
  StreamData *stream_data;

  if (!check_permission (monitor, invocation))
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_ACCESS_DENIED,
                                             "Permission denied");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  if (g_variant_lookup (arg_options,
                        "cursor-mode", "u", &cursor_mode_value,
                        NULL))
    cursor_mode = cursor_mode_value;

  if (monitor->is_owned && !monitor->virtual_monitor)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Monitor removed");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  if (monitor->virtual_monitor &&
      g_hash_table_size (monitor->streams) == 0 &&
      g_hash_table_size (monitor->pending_streams) == 0)
    {
      g_autoptr (MetaStreamVirtual) stream_virtual = NULL;
      MetaStreamVirtualFlags flags = META_STREAM_VIRTUAL_FLAG_DYNAMIC_SIZE;

      stream_virtual =
        meta_stream_virtual_new_for_virtual_monitor (backend,
                                                     monitor->virtual_monitor,
                                                     cursor_mode,
                                                     flags,
                                                     &error);
      if (!stream_virtual)
        {
          g_dbus_method_invocation_return_error (invocation,
                                                 G_DBUS_ERROR,
                                                 G_DBUS_ERROR_FAILED,
                                                 "Failed to create stream: %s",
                                                 error->message);
          return G_DBUS_METHOD_INVOCATION_HANDLED;
        }

      stream = META_STREAM (g_steal_pointer (&stream_virtual));
    }
  else
    {
      g_autoptr (MetaStreamMonitor) stream_monitor = NULL;

      stream_monitor =
        meta_stream_monitor_new (backend,
                                 monitor->monitor,
                                 cursor_mode,
                                 &error);
      if (!stream_monitor)
        {
          g_dbus_method_invocation_return_error (invocation,
                                                 G_DBUS_ERROR,
                                                 G_DBUS_ERROR_FAILED,
                                                 "Failed to create stream: %s",
                                                 error->message);
          return G_DBUS_METHOD_INVOCATION_HANDLED;
        }

      stream = META_STREAM (g_steal_pointer (&stream_monitor));
    }

  stream_data = g_new0 (StreamData, 1);
  stream_data->id = g_strdup_printf ("%" G_GUINT64_FORMAT,
                                     ++monitor->id_counter);
  g_object_set_qdata_full (G_OBJECT (stream), stream_data_quark,
                           stream_data, (GDestroyNotify) stream_data_free);

  if (!meta_stream_start (stream, &error))
    {
      g_dbus_method_invocation_return_error (invocation,
                                             G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Failed to start stream: %s",
                                             error->message);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  g_signal_connect (stream, "ready",
                    G_CALLBACK (on_stream_ready), monitor);
  g_signal_connect (stream, "closed",
                    G_CALLBACK (on_stream_closed), monitor);
  g_hash_table_insert (monitor->streams,
                       g_strdup (stream_data->id),
                       g_steal_pointer (&stream));
  g_hash_table_insert (monitor->pending_streams,
                       g_strdup (stream_data->id),
                       g_steal_pointer (&invocation));

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
handle_close_pipe_wire_stream (MetaDBusFdoRemoteDesktop1Monitor *skeleton,
                               GDBusMethodInvocation            *invocation,
                               const gchar                      *arg_id)
{
  MetaRemotePlatformMonitor *monitor = META_REMOTE_PLATFORM_MONITOR (skeleton);

  if (!check_permission (monitor, invocation))
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_ACCESS_DENIED,
                                             "Permission denied");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  g_hash_table_remove (monitor->streams, arg_id);

  meta_dbus_fdo_remote_desktop1_monitor_complete_close_pipe_wire_stream (skeleton,
                                                                         invocation);
  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
handle_remove (MetaDBusFdoRemoteDesktop1Monitor *skeleton,
               GDBusMethodInvocation            *invocation)
{
  MetaRemotePlatformMonitor *monitor = META_REMOTE_PLATFORM_MONITOR (skeleton);

  if (!check_permission (monitor, invocation))
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_ACCESS_DENIED,
                                             "Permission denied");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  if (!monitor->virtual_monitor)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Can't remove monitor from "
                                             "other session");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  g_clear_pointer (&monitor->virtual_monitor, meta_virtual_monitor_destroy);

  meta_dbus_fdo_remote_desktop1_monitor_complete_remove (skeleton, invocation);
  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static void
meta_dbus_fdo_remote_desktop1_monitor_init_iface (MetaDBusFdoRemoteDesktop1MonitorIface *iface)
{
  iface->handle_open_pipe_wire_stream = handle_open_pipe_wire_stream;
  iface->handle_close_pipe_wire_stream = handle_close_pipe_wire_stream;
  iface->handle_remove = handle_remove;
}

static void
meta_remote_platform_monitor_dispose (GObject *object)
{
  MetaRemotePlatformMonitor *monitor = META_REMOTE_PLATFORM_MONITOR (object);

  if (monitor->object_path)
    {
      GDBusInterfaceSkeleton *skeleton = G_DBUS_INTERFACE_SKELETON (monitor);
      GDBusConnection *connection =
        g_dbus_interface_skeleton_get_connection (skeleton);
      const char *peer_name =
        meta_remote_platform_session_get_peer_name (monitor->session);
      GVariantBuilder builder;
      GVariant *options;

      g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sv}"));
      options = g_variant_builder_end (&builder);
      g_dbus_connection_emit_signal (connection,
                                     peer_name,
                                     monitor->object_path,
                                     "org.freedesktop.RemoteDesktop1.Monitor",
                                     "Removed",
                                     g_variant_new ("(@a{sv})", options),
                                     NULL);

      meta_remote_platform_session_monitor_removed (monitor->session,
                                                    monitor->object_path);

      g_clear_pointer (&monitor->object_path, g_free);
    }

  G_OBJECT_CLASS (meta_remote_platform_monitor_parent_class)->dispose (object);
}

static void
meta_remote_platform_monitor_class_init (MetaRemotePlatformMonitorClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = meta_remote_platform_monitor_dispose;

  stream_data_quark =
    g_quark_from_static_string ("meta-remote-platform-monitor-stream-data");
}

static void
meta_remote_platform_monitor_init (MetaRemotePlatformMonitor *monitor)
{
  monitor->pending_streams = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                    g_free, cancel_invocation);
  monitor->streams = g_hash_table_new_full (g_str_hash, g_str_equal,
                                            g_free, g_object_unref);
}

MetaRemotePlatformMonitor *
meta_remote_platform_monitor_new (MetaRemotePlatformSession  *session,
                                  MetaMonitor                *monitor,
                                  MetaVirtualMonitor         *virtual_monitor,
                                  GError                    **error)
{
  MetaDBusFdoRemoteDesktop1Monitor *interface;
  g_autoptr (MetaRemotePlatformMonitor) monitor_object = NULL;
  GVariantBuilder cursor_modes_builder;
  GVariantBuilder properties_builder;
  const char *name;
  MonitorType monitor_type;
  const char *session_path;
  static unsigned int global_monitor_number = 0;

  monitor_object = g_object_new (META_TYPE_REMOTE_PLATFORM_MONITOR, NULL);
  monitor_object->session = session;
  monitor_object->monitor = monitor;
  g_set_object (&monitor_object->virtual_monitor, virtual_monitor);
  if (virtual_monitor)
    monitor_object->is_owned = TRUE;

  interface = META_DBUS_FDO_REMOTE_DESKTOP1_MONITOR (monitor_object);

  g_variant_builder_init (&cursor_modes_builder, G_VARIANT_TYPE ("au"));
  g_variant_builder_add (&cursor_modes_builder, "u", CURSOR_MODE_HIDDEN);
  g_variant_builder_add (&cursor_modes_builder, "u", CURSOR_MODE_EMBEDDED);
  g_variant_builder_add (&cursor_modes_builder, "u", CURSOR_MODE_METADATA);
  meta_dbus_fdo_remote_desktop1_monitor_set_cursor_modes (
    interface, g_variant_builder_end (&cursor_modes_builder));

  g_variant_builder_init (&properties_builder, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&properties_builder, "{sv}",
                         "owned",
                         g_variant_new_boolean (FALSE));
  name = meta_monitor_get_connector (monitor);
  g_variant_builder_add (&properties_builder, "{sv}",
                         "name",
                         g_variant_new_string (name));
  monitor_type = meta_monitor_is_virtual (monitor) ? MONITOR_TYPE_VIRTUAL
                                                   : MONITOR_TYPE_PHYSICAL;
  g_variant_builder_add (&properties_builder, "{sv}",
                         "type",
                         g_variant_new_uint32 (monitor_type));
  meta_dbus_fdo_remote_desktop1_monitor_set_properties (
    interface, g_variant_builder_end (&properties_builder));
  meta_dbus_fdo_remote_desktop1_monitor_set_version (
    interface, REMOTE_DESKTOP1_MONITOR_API_VERSION);

  session_path =
    meta_dbus_session_get_object_path (META_DBUS_SESSION (session));
  monitor_object->object_path = g_strdup_printf ("%s/Monitor/u%u",
                                                 session_path,
                                                 ++global_monitor_number);

  monitor_object->object_skeleton =
    g_dbus_object_skeleton_new (monitor_object->object_path);
  g_dbus_object_skeleton_add_interface (monitor_object->object_skeleton,
                                        G_DBUS_INTERFACE_SKELETON (monitor_object));

  return g_steal_pointer (&monitor_object);
}

void
meta_remote_platform_monitor_destroy (MetaRemotePlatformMonitor *monitor)
{
  g_object_run_dispose (G_OBJECT (monitor));
  g_object_unref (monitor);
}

const char *
meta_remote_platform_monitor_get_object_path (MetaRemotePlatformMonitor *monitor)
{
  return monitor->object_path;
}

GDBusObjectSkeleton *
meta_remote_platform_monitor_get_object_skeleton (MetaRemotePlatformMonitor *monitor)
{
  return monitor->object_skeleton;
}
