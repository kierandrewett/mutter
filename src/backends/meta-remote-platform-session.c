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

#include "backends/meta-remote-platform-session.h"

#include <fcntl.h>
#include <gio/gunixfdlist.h>
#include <glib-unix.h>
#include <stdlib.h>
#include <unistd.h>

#include "backends/meta-backend-private.h"
#include "backends/meta-clipboard-session.h"
#include "backends/meta-dbus-session-watcher.h"
#include "backends/meta-dbus-session-manager.h"
#include "backends/meta-eis.h"
#include "backends/meta-monitor-private.h"
#include "backends/meta-remote-access-controller-private.h"
#include "backends/meta-remote-platform-monitor.h"
#include "backends/meta-virtual-monitor.h"

#define REMOTE_DESKTOP1_SESSION_DBUS_PATH "/org/freedesktop/RemoteDesktop1/Session"
#define REMOTE_DESKTOP1_SESSION_API_VERSION 1
#define REMOTE_DESKTOP1_CLIPBOARD_API_VERSION 1
#define REMOTE_DESKTOP1_KEYMAP_CONTROL_API_VERSION 1

#define META_TYPE_REMOTE_PLATFORM_CLIPBOARD (meta_remote_platform_clipboard_get_type ())
G_DECLARE_FINAL_TYPE (MetaRemotePlatformClipboard,
                      meta_remote_platform_clipboard,
                      META, REMOTE_PLATFORM_CLIPBOARD,
                      MetaDBusFdoRemoteDesktop1ClipboardSkeleton)

#define META_TYPE_REMOTE_PLATFORM_KEYMAP_CONTROL (meta_remote_platform_keymap_control_get_type ())
G_DECLARE_FINAL_TYPE (MetaRemotePlatformKeymapControl,
                      meta_remote_platform_keymap_control,
                      META, REMOTE_PLATFORM_KEYMAP_CONTROL,
                      MetaDBusFdoRemoteDesktop1KeymapControlSkeleton)

enum
{
  PROP_0,

  N_PROPS
};

typedef enum _MetaRemotePlatformKeymapType
{
  META_REMOTE_PLATFORM_KEYMAP_TYPE_XKB = 0,
} MetaRemotePlatformKeymapType;

typedef enum _MetaRemotePlatformXkbKeymapFormat
{
  META_REMOTE_PLATFORM_XKB_KEYMAP_FORMAT_XKB_V1 = 1,
  META_REMOTE_PLATFORM_XKB_KEYMAP_FORMAT_XKB_V2 = 2,
} MetaRemotePlatformXkbKeymapFormat;

#define SUPPORTED_XKB_KEYMAP_FORMATS (1 << META_REMOTE_PLATFORM_XKB_KEYMAP_FORMAT_XKB_V1)

typedef enum _MetaRemotePlatformKeymapSource
{
  META_REMOTE_PLATFORM_KEYMAP_SOURCE_EXTERNAL = 0,
  META_REMOTE_PLATFORM_KEYMAP_SOURCE_SESSION = 1,
} MetaRemotePlatformKeymapSource;

struct _MetaRemotePlatformSession
{
  MetaDBusFdoRemoteDesktop1SessionSkeleton parent;

  MetaDbusSessionManager *session_manager;

  GDBusConnection *connection;
  char *peer_name;
  char *object_path;

  GDBusObjectManagerServer *object_manager;

  MetaRemotePlatformSessionHandle *handle;

  MetaRemotePlatformClipboard *clipboard;
  MetaRemotePlatformKeymapControl *keymap_control;

  MetaEis *eis;

  GHashTable *pending_virtual_monitors;

  GHashTable *mapping_ids;
  GHashTable *monitors;

  gulong monitors_changed_handler_id;
};

struct _MetaRemotePlatformSessionHandle
{
  MetaRemoteAccessHandle parent;

  MetaRemotePlatformSession *session;
};

struct _MetaRemotePlatformClipboard
{
  MetaDBusFdoRemoteDesktop1ClipboardSkeleton parent;

  MetaRemotePlatformSession *session;

  MetaClipboardSession *clipboard;
};

struct _MetaRemotePlatformKeymapControl
{
  MetaDBusFdoRemoteDesktop1KeymapControlSkeleton parent;

  MetaRemotePlatformSession *session;

  MetaKeymapDescription *keymap_description;
  MetaKeymapDescriptionOwner *keymap_owner;

  gulong keymap_changed_handler_id;
  gulong keymap_layout_group_changed_handler_id;
  gulong keymap_state_changed_handler_id;

  GCancellable *cancellable;
};

static void meta_dbus_fdo_remote_desktop1_session_init_iface (MetaDBusFdoRemoteDesktop1SessionIface *iface);

static void initable_init_iface (GInitableIface *iface);

static void meta_dbus_session_init_iface (MetaDbusSessionInterface *iface);

G_DEFINE_TYPE_WITH_CODE (MetaRemotePlatformSession,
                         meta_remote_platform_session,
                         META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_SESSION_SKELETON,
                         G_IMPLEMENT_INTERFACE (G_TYPE_INITABLE,
                                                initable_init_iface)
                         G_IMPLEMENT_INTERFACE (META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_SESSION,
                                                meta_dbus_fdo_remote_desktop1_session_init_iface)
                         G_IMPLEMENT_INTERFACE (META_TYPE_DBUS_SESSION,
                                                meta_dbus_session_init_iface))

G_DEFINE_TYPE (MetaRemotePlatformSessionHandle,
               meta_remote_platform_session_handle,
               META_TYPE_REMOTE_ACCESS_HANDLE)

static MetaRemotePlatformSessionHandle * meta_remote_platform_session_handle_new (MetaRemotePlatformSession *session);

static void meta_dbus_fdo_remote_desktop1_clipboard_init_iface (MetaDBusFdoRemoteDesktop1ClipboardIface *iface);

G_DEFINE_TYPE_WITH_CODE (MetaRemotePlatformClipboard,
                         meta_remote_platform_clipboard,
                         META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_CLIPBOARD_SKELETON,
                         G_IMPLEMENT_INTERFACE (META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_CLIPBOARD,
                                                meta_dbus_fdo_remote_desktop1_clipboard_init_iface))

static MetaRemotePlatformClipboard * meta_remote_platform_clipboard_new (MetaRemotePlatformSession  *session,
                                                                         GError                    **error);

static void meta_dbus_fdo_remote_desktop1_keymap_control_init_iface (MetaDBusFdoRemoteDesktop1KeymapControlIface *iface);

G_DEFINE_TYPE_WITH_CODE (MetaRemotePlatformKeymapControl,
                         meta_remote_platform_keymap_control,
                         META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_KEYMAP_CONTROL_SKELETON,
                         G_IMPLEMENT_INTERFACE (META_DBUS_FDO_TYPE_REMOTE_DESKTOP1_KEYMAP_CONTROL,
                                                meta_dbus_fdo_remote_desktop1_keymap_control_init_iface))

static MetaRemotePlatformKeymapControl * meta_remote_platform_keymap_control_new (MetaRemotePlatformSession  *session,
                                                                                  GError                    **error);

static void
meta_remote_platform_session_handle_stop (MetaRemoteAccessHandle *handle)
{
  MetaRemotePlatformSession *session;

  session = META_REMOTE_PLATFORM_SESSION_HANDLE (handle)->session;
  meta_dbus_session_queue_close (META_DBUS_SESSION (session));
}

static void
meta_remote_platform_session_handle_class_init (MetaRemotePlatformSessionHandleClass *klass)
{
  MetaRemoteAccessHandleClass *remote_access_handle_class =
    META_REMOTE_ACCESS_HANDLE_CLASS (klass);

  remote_access_handle_class->stop = meta_remote_platform_session_handle_stop;
}

static void
meta_remote_platform_session_handle_init (MetaRemotePlatformSessionHandle *handle)
{
}

static MetaRemotePlatformSessionHandle *
meta_remote_platform_session_handle_new (MetaRemotePlatformSession *session)
{
  MetaRemotePlatformSessionHandle *handle;

  handle = g_object_new (META_TYPE_REMOTE_PLATFORM_SESSION_HANDLE, NULL);
  handle->session = session;

  return handle;
}

static void
init_remote_access_handle (MetaRemotePlatformSession *session)
{
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  MetaRemoteAccessController *remote_access_controller;
  MetaRemoteAccessHandle *remote_access_handle;

  session->handle = meta_remote_platform_session_handle_new (session);

  remote_access_controller = meta_backend_get_remote_access_controller (backend);
  remote_access_handle = META_REMOTE_ACCESS_HANDLE (session->handle);
  meta_remote_access_controller_notify_new_handle (remote_access_controller,
                                                   remote_access_handle);
}

static gboolean
check_permission (MetaRemotePlatformSession *session,
                  GDBusMethodInvocation     *invocation)
{
  const char *peer_name;

  peer_name = meta_remote_platform_session_get_peer_name (session);
  return g_strcmp0 (peer_name,
                    g_dbus_method_invocation_get_sender (invocation)) == 0;
}

static gboolean
handle_connect_to_eis (MetaDBusFdoRemoteDesktop1Session *skeleton,
                       GDBusMethodInvocation            *invocation,
                       GUnixFDList                      *fd_list_in,
                       GVariant                         *arg_options)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (skeleton);
  g_autoptr (GUnixFDList) fd_list = NULL;
  g_autoptr (GError) error = NULL;
  int fd_idx;
  GVariant *fd_variant;
  g_autofd int fd = -1;

  if (!check_permission (session, invocation))
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_ACCESS_DENIED,
                                             "Permission denied");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  fd = meta_eis_add_client_get_fd (session->eis);
  if (fd < 0)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Failed to create socket: %s",
                                             g_strerror (-fd));
      fd = -1;
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  fd_list = g_unix_fd_list_new ();
  fd_idx = g_unix_fd_list_append (fd_list, fd, &error);
  if (fd_idx < 0)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Failed to append socket fd to "
                                             "fd list: %s",
                                             error->message);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }
  fd_variant = g_variant_new_handle (fd_idx);

  meta_dbus_fdo_remote_desktop1_session_complete_connect_to_eis (skeleton,
                                                             invocation,
                                                             fd_list,
                                                             fd_variant);

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
handle_create_virtual_monitor (MetaDBusFdoRemoteDesktop1Session *skeleton,
                               GDBusMethodInvocation            *invocation,
                               GVariant                         *arg_options)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (skeleton);
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);
  g_autofree char *serial = NULL;
  g_autoptr (MetaVirtualMonitorInfo) virtual_monitor_info = NULL;
  g_autoptr (MetaVirtualMonitor) virtual_monitor;
  g_autoptr (GError) error = NULL;

  if (!check_permission (session, invocation))
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_ACCESS_DENIED,
                                             "Permission denied");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  serial = meta_generate_next_virtual_monitor_serial ();
  virtual_monitor_info = meta_virtual_monitor_info_new ("MetaVendor",
                                                        "Virtual Monitor",
                                                        serial,
                                                        NULL);
  virtual_monitor =
    meta_monitor_manager_create_virtual_monitor (monitor_manager,
                                                 virtual_monitor_info,
                                                 &error);

  g_hash_table_insert (session->pending_virtual_monitors,
                       g_steal_pointer (&virtual_monitor),
                       g_steal_pointer (&invocation));

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
handle_destroy (MetaDBusFdoRemoteDesktop1Session *skeleton,
                GDBusMethodInvocation            *invocation,
                GVariant                         *arg_options)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (skeleton);

  if (!check_permission (session, invocation))
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_ACCESS_DENIED,
                                             "Permission denied");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  meta_dbus_session_close (META_DBUS_SESSION (skeleton));
  meta_dbus_fdo_remote_desktop1_session_complete_destroy (skeleton, invocation);
  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
handle_enable_clipboard (MetaDBusFdoRemoteDesktop1Session *skeleton,
                         GDBusMethodInvocation            *invocation)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (skeleton);
  const char *object_path = session->object_path;
  g_autoptr (GError) error = NULL;

  if (session->clipboard)
    {
      g_dbus_method_invocation_return_error (invocation,
                                             G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Already enabled");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  session->clipboard = meta_remote_platform_clipboard_new (session, &error);
  if (!session->clipboard)
    {
      g_dbus_method_invocation_return_gerror (invocation, error);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  meta_dbus_fdo_remote_desktop1_session_complete_enable_clipboard (skeleton,
                                                                   invocation,
                                                                   object_path);
  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
handle_enable_keymap_control (MetaDBusFdoRemoteDesktop1Session *skeleton,
                              GDBusMethodInvocation            *invocation)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (skeleton);
  const char *object_path = session->object_path;
  g_autoptr (GError) error = NULL;

  if (session->keymap_control)
    {
      g_dbus_method_invocation_return_error (invocation,
                                             G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Already enabled");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  session->keymap_control =
    meta_remote_platform_keymap_control_new (session, &error);
  if (!session->keymap_control)
    {
      g_dbus_method_invocation_return_gerror (invocation, error);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  meta_dbus_fdo_remote_desktop1_session_complete_enable_keymap_control (skeleton,
                                                                        invocation,
                                                                        object_path);
  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static void
meta_dbus_fdo_remote_desktop1_session_init_iface (MetaDBusFdoRemoteDesktop1SessionIface *iface)
{
  iface->handle_connect_to_eis = handle_connect_to_eis;
  iface->handle_create_virtual_monitor = handle_create_virtual_monitor;
  iface->handle_destroy = handle_destroy;
  iface->handle_enable_clipboard = handle_enable_clipboard;
  iface->handle_enable_keymap_control = handle_enable_keymap_control;
}

static const char *
meta_remote_platform_session_get_object_path (MetaDbusSession *dbus_session)
{
  MetaRemotePlatformSession *session =
    META_REMOTE_PLATFORM_SESSION (dbus_session);

  return session->object_path;
}

static void
meta_remote_platform_session_close (MetaDbusSession *dbus_session)
{
  MetaRemotePlatformSession *session =
    META_REMOTE_PLATFORM_SESSION (dbus_session);
  MetaDBusFdoRemoteDesktop1Session *skeleton =
    META_DBUS_FDO_REMOTE_DESKTOP1_SESSION (session);
  GVariantBuilder builder;
  GVariant *options;

  g_clear_object (&session->eis);

  meta_dbus_session_notify_closed (META_DBUS_SESSION (session));

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sv}"));
  options = g_variant_builder_end (&builder);
  meta_dbus_fdo_remote_desktop1_session_emit_destroyed (skeleton, options);

  if (meta_is_topic_enabled (META_DEBUG_REMOTE_DESKTOP))
    {
      GDBusInterfaceSkeleton *interface_skeleton =
        G_DBUS_INTERFACE_SKELETON (session);
      GDBusInterfaceInfo *info =
        g_dbus_interface_skeleton_get_info (interface_skeleton);

      meta_topic (META_DEBUG_REMOTE_DESKTOP, "Unexporting %s interface on %s",
                  info->name, session->object_path);
    }
  g_clear_pointer (&session->monitors, g_hash_table_unref);

  g_clear_object (&session->object_manager);
  g_dbus_interface_skeleton_unexport (G_DBUS_INTERFACE_SKELETON (session));

  if (session->handle)
    {
      MetaRemoteAccessHandle *remote_access_handle =
        META_REMOTE_ACCESS_HANDLE (session->handle);

      meta_remote_access_handle_notify_stopped (remote_access_handle);
    }

  g_object_unref (session);
}

static void
meta_dbus_session_init_iface (MetaDbusSessionInterface *iface)
{
  iface->get_object_path = meta_remote_platform_session_get_object_path;
  iface->close = meta_remote_platform_session_close;
}

static void
take_pending_virtual_monitor (MetaRemotePlatformSession  *session,
                              MetaMonitor                *monitor,
                              MetaVirtualMonitor        **out_virtual_monitor,
                              GDBusMethodInvocation     **out_invocation)
{
  GHashTableIter iter;
  gpointer key, value;

  if (!meta_monitor_is_virtual (monitor))
    return;

  g_hash_table_iter_init (&iter, session->pending_virtual_monitors);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      MetaVirtualMonitor *virtual_monitor = META_VIRTUAL_MONITOR (key);
      GDBusMethodInvocation *invocation = G_DBUS_METHOD_INVOCATION (value);

      if (meta_virtual_monitor_get_output (virtual_monitor) ==
          meta_monitor_get_main_output (monitor))
        {
          g_hash_table_iter_steal (&iter);
          *out_virtual_monitor = virtual_monitor;
          *out_invocation = invocation;
          return;
        }
    }

  return;
}

static void
update_monitor_objects (MetaRemotePlatformSession *session)
{
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);
  GHashTable *new_monitors;
  GList *l;

  new_monitors =
    g_hash_table_new_full (NULL,
                           NULL,
                           NULL,
                           (GDestroyNotify) meta_remote_platform_monitor_destroy);

  for (l = meta_monitor_manager_get_monitors (monitor_manager); l; l = l->next)
    {
      MetaMonitor *monitor = META_MONITOR (l->data);
      MetaRemotePlatformMonitor *monitor_object = NULL;
      g_autoptr (GError) error = NULL;

      if (!meta_monitor_is_active (monitor) &&
          !meta_monitor_is_virtual (monitor))
        continue;

      if (session->monitors)
        {
          g_hash_table_steal_extended (session->monitors, monitor,
                                       NULL, (gpointer *) &monitor_object);
        }

      if (!monitor_object)
        {
          g_autoptr (MetaVirtualMonitor) virtual_monitor = NULL;
          g_autoptr (GDBusMethodInvocation) invocation = NULL;

          take_pending_virtual_monitor (session, monitor,
                                        &virtual_monitor, &invocation);

          if (meta_monitor_is_virtual (monitor) && !virtual_monitor)
            continue;

          monitor_object = meta_remote_platform_monitor_new (session,
                                                             monitor,
                                                             virtual_monitor,
                                                             &error);
          if (!monitor_object)
            {
              if (invocation)
                {
                  g_dbus_method_invocation_return_error (g_steal_pointer (&invocation),
                                                         G_DBUS_ERROR,
                                                         G_DBUS_ERROR_FAILED,
                                                         "Failed to create monitor D-Bus object: %s",
                                                         error->message);
                }

              g_warning ("Failed to create monitor D-Bus object: %s",
                         error->message);
            }
          else
            {
              GDBusObjectSkeleton *object_skeleton;

              if (invocation)
                {
                  const char *object_path;
                  MetaDBusFdoRemoteDesktop1Session *skeleton;

                  object_path =
                    meta_remote_platform_monitor_get_object_path (monitor_object);

                  skeleton = META_DBUS_FDO_REMOTE_DESKTOP1_SESSION (session);
                  meta_dbus_fdo_remote_desktop1_session_complete_create_virtual_monitor (
                    skeleton,
                    g_steal_pointer (&invocation),
                    object_path);
                }

              object_skeleton =
                meta_remote_platform_monitor_get_object_skeleton (monitor_object);
              g_dbus_object_manager_server_export (session->object_manager,
                                                   object_skeleton);
            }
        }

      g_hash_table_insert (new_monitors, monitor, monitor_object);
    }

  g_clear_pointer (&session->monitors, g_hash_table_unref);
  session->monitors = new_monitors;
}

static gboolean
meta_remote_platform_session_initable_init (GInitable     *initable,
                                            GCancellable  *cancellable,
                                            GError       **error)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (initable);
  MetaDBusFdoRemoteDesktop1Session *interface =
    META_DBUS_FDO_REMOTE_DESKTOP1_SESSION (session);
  GDBusInterfaceSkeleton *interface_skeleton = G_DBUS_INTERFACE_SKELETON (session);
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);
  g_autofree char *object_server_path = NULL;
  GDBusObjectManagerServer *object_server;

  session->eis = meta_eis_new (backend);
  meta_eis_enable (session->eis,
                   META_EIS_DEVICE_TYPE_KEYBOARD |
                   META_EIS_DEVICE_TYPE_POINTER |
                   META_EIS_DEVICE_TYPE_TOUCHSCREEN);
  meta_eis_enable_monitor_viewports (session->eis);

  session->connection =
    meta_dbus_session_manager_get_connection (session->session_manager);
  session->mapping_ids = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                g_free, NULL);

  object_server_path = g_strdup_printf ("%s", session->object_path);
  object_server = g_dbus_object_manager_server_new (object_server_path);
  session->object_manager = object_server;

  update_monitor_objects (session);
  session->monitors_changed_handler_id =
    g_signal_connect_swapped (monitor_manager, "monitors-changed",
                              G_CALLBACK (update_monitor_objects), session);

  if (meta_is_topic_enabled (META_DEBUG_REMOTE_DESKTOP))
    {
      GDBusInterfaceInfo *info =
        g_dbus_interface_skeleton_get_info (interface_skeleton);

      meta_topic (META_DEBUG_REMOTE_DESKTOP, "Exporting %s interface on %s",
                  info->name, session->object_path);
    }

  meta_dbus_fdo_remote_desktop1_session_set_version (
    interface, REMOTE_DESKTOP1_SESSION_API_VERSION);

  if (!g_dbus_interface_skeleton_export (interface_skeleton,
                                         session->connection,
                                         session->object_path,
                                         error))
    return FALSE;

  g_dbus_object_manager_server_set_connection (object_server, session->connection);

  init_remote_access_handle (session);

  return TRUE;
}

static void
initable_init_iface (GInitableIface *iface)
{
  iface->init = meta_remote_platform_session_initable_init;
}

static void
meta_remote_platform_session_finalize (GObject *object)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (object);
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);

  g_clear_signal_handler (&session->monitors_changed_handler_id,
                          monitor_manager);

  g_clear_pointer (&session->pending_virtual_monitors, g_hash_table_unref);

  g_clear_object (&session->clipboard);
  g_clear_pointer (&session->mapping_ids, g_hash_table_unref);

  g_free (session->peer_name);
  g_free (session->object_path);

  g_clear_object (&session->handle);

  g_clear_object (&session->clipboard);
  g_clear_object (&session->keymap_control);

  G_OBJECT_CLASS (meta_remote_platform_session_parent_class)->finalize (object);
}

static void
meta_remote_platform_session_set_property (GObject      *object,
                                           guint         prop_id,
                                           const GValue *value,
                                           GParamSpec   *pspec)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (object);

  switch (prop_id)
    {
    case N_PROPS + META_DBUS_SESSION_PROP_SESSION_MANAGER:
      session->session_manager = g_value_get_object (value);
      break;
    case N_PROPS + META_DBUS_SESSION_PROP_PEER_NAME:
      session->peer_name = g_value_dup_string (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
meta_remote_platform_session_get_property (GObject    *object,
                                           guint       prop_id,
                                           GValue     *value,
                                           GParamSpec *pspec)
{
  MetaRemotePlatformSession *session = META_REMOTE_PLATFORM_SESSION (object);

  switch (prop_id)
    {
    case N_PROPS + META_DBUS_SESSION_PROP_SESSION_MANAGER:
      g_value_set_object (value, session->session_manager);
      break;
    case N_PROPS + META_DBUS_SESSION_PROP_PEER_NAME:
      g_value_set_string (value, session->peer_name);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
meta_remote_platform_session_class_init (MetaRemotePlatformSessionClass *klass)
{

  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = meta_remote_platform_session_finalize;
  object_class->set_property = meta_remote_platform_session_set_property;
  object_class->get_property = meta_remote_platform_session_get_property;

  meta_dbus_session_install_properties (object_class, N_PROPS);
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
meta_remote_platform_session_init (MetaRemotePlatformSession *session)
{
  static unsigned int global_session_number = 0;

  session->object_path =
    g_strdup_printf (REMOTE_DESKTOP1_SESSION_DBUS_PATH "/u%u",
                     ++global_session_number);
  session->pending_virtual_monitors =
    g_hash_table_new_full (NULL, NULL, g_object_unref, cancel_invocation);
}

const char *
meta_remote_platform_session_get_peer_name (MetaRemotePlatformSession *session)
{
  return session->peer_name;
}

GDBusConnection *
meta_remote_platform_session_get_connection (MetaRemotePlatformSession *session)
{
  return session->connection;
}

MetaEis *
meta_remote_platform_session_get_eis (MetaRemotePlatformSession *session)
{
  return session->eis;
}

MetaDbusSessionManager *
meta_remote_platform_session_get_session_manager (MetaRemotePlatformSession *session)
{
  return session->session_manager;
}

static gboolean
clipboard_handle_set_selection (MetaDBusFdoRemoteDesktop1Clipboard *skeleton,
                                GDBusMethodInvocation           *invocation,
                                GVariant                        *arg_options)
{
  MetaRemotePlatformClipboard *clipboard =
    META_REMOTE_PLATFORM_CLIPBOARD (skeleton);
  g_autoptr (GVariant) mime_types_variant = NULL;
  g_autoptr (GError) error = NULL;

  if (!clipboard->clipboard)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Clipboard not enabled");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  if (!meta_clipboard_session_set_selection (clipboard->clipboard,
                                             arg_options,
                                             &error))
    {
      g_dbus_method_invocation_return_gerror (invocation, error);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  meta_dbus_fdo_remote_desktop1_clipboard_complete_set_selection (skeleton,
                                                              invocation);

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
clipboard_handle_selection_write (MetaDBusFdoRemoteDesktop1Clipboard *skeleton,
                                  GDBusMethodInvocation           *invocation,
                                  GUnixFDList                     *fd_list_in,
                                  unsigned int                     arg_serial,
                                  GVariant                        *arg_options)
{
  MetaRemotePlatformClipboard *clipboard =
    META_REMOTE_PLATFORM_CLIPBOARD (skeleton);
  g_autoptr (GError) error = NULL;
  g_autoptr (GUnixFDList) fd_list = NULL;
  g_autoptr (GVariant) fd_variant = NULL;

  if (!clipboard->clipboard)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Clipboard not enabled");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  if (!meta_clipboard_session_selection_write (clipboard->clipboard,
                                               arg_serial,
                                               &fd_list,
                                               &fd_variant,
                                               &error))
    {
      g_dbus_method_invocation_return_gerror (invocation, error);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  meta_dbus_fdo_remote_desktop1_clipboard_complete_selection_write (skeleton,
                                                                invocation,
                                                                fd_list,
                                                                fd_variant);

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
clipboard_handle_selection_write_done (MetaDBusFdoRemoteDesktop1Clipboard *skeleton,
                                       GDBusMethodInvocation           *invocation,
                                       unsigned int                     arg_serial,
                                       gboolean                         arg_success,
                                       GVariant                        *arg_options)
{
  MetaRemotePlatformClipboard *clipboard =
    META_REMOTE_PLATFORM_CLIPBOARD (skeleton);

  meta_topic (META_DEBUG_REMOTE_DESKTOP,
              "Write selection done for %s",
              g_dbus_method_invocation_get_sender (invocation));

  if (!clipboard->clipboard)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Clipboard not enabled");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  meta_dbus_fdo_remote_desktop1_clipboard_complete_selection_write_done (skeleton,
                                                                     invocation);

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean
clipboard_handle_selection_read (MetaDBusFdoRemoteDesktop1Clipboard *skeleton,
                                 GDBusMethodInvocation           *invocation,
                                 GUnixFDList                     *fd_list_in,
                                 const char                      *mime_type,
                                 GVariant                        *arg_options)
{
  MetaRemotePlatformClipboard *clipboard =
    META_REMOTE_PLATFORM_CLIPBOARD (skeleton);
  g_autoptr (GError) error = NULL;
  g_autoptr (GUnixFDList) fd_list = NULL;
  g_autoptr (GVariant) fd_variant = NULL;

  if (!clipboard->clipboard)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Clipboard not enabled");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  if (!meta_clipboard_session_selection_read (clipboard->clipboard,
                                              mime_type,
                                              &fd_list,
                                              &fd_variant,
                                              &error))
    {
      g_dbus_method_invocation_return_gerror (invocation, error);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  meta_dbus_fdo_remote_desktop1_clipboard_complete_selection_read (skeleton,
                                                               invocation,
                                                               fd_list,
                                                               fd_variant);

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static void
meta_dbus_fdo_remote_desktop1_clipboard_init_iface (MetaDBusFdoRemoteDesktop1ClipboardIface *iface)
{
  iface->handle_set_selection = clipboard_handle_set_selection;
  iface->handle_selection_write = clipboard_handle_selection_write;
  iface->handle_selection_write_done = clipboard_handle_selection_write_done;
  iface->handle_selection_read = clipboard_handle_selection_read;
}

static void
meta_remote_platform_clipboard_finalize (GObject *object)
{
  MetaRemotePlatformClipboard *clipboard =
    META_REMOTE_PLATFORM_CLIPBOARD (object);

  g_dbus_interface_skeleton_unexport (G_DBUS_INTERFACE_SKELETON (clipboard));
  g_clear_object (&clipboard->clipboard);

  G_OBJECT_CLASS (meta_remote_platform_clipboard_parent_class)->finalize (object);
}

static void
meta_remote_platform_clipboard_class_init (MetaRemotePlatformClipboardClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = meta_remote_platform_clipboard_finalize;
}

static void
meta_remote_platform_clipboard_init (MetaRemotePlatformClipboard *clipboard)
{
}

static void
on_clipboard_owner_changed (MetaClipboardSession        *clipboard_session,
                            GVariant                    *options,
                            MetaRemotePlatformClipboard *clipboard)
{
  g_dbus_connection_emit_signal (clipboard->session->connection,
                                 clipboard->session->peer_name,
                                 clipboard->session->object_path,
                                 "org.freedesktop.RemoteDesktop1.Clipboard",
                                 "SelectionOwnerChanged",
                                 g_variant_new ("(@a{sv})", options),
                                 NULL);
}

static void
on_clipboard_transfer (MetaClipboardSession        *clipboard_session,
                       const char                  *mime_type,
                       unsigned int                 transfer_serial,
                       MetaRemotePlatformClipboard *clipboard)
{
  const char *object_path;
  GVariantBuilder builder;
  GVariant *options;

  object_path = g_dbus_interface_skeleton_get_object_path (
    G_DBUS_INTERFACE_SKELETON (clipboard));

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sv}"));
  options = g_variant_builder_end (&builder);
  g_dbus_connection_emit_signal (clipboard->session->connection,
                                 clipboard->session->peer_name,
                                 object_path,
                                 "org.freedesktop.RemoteDesktop1.Clipboard",
                                 "SelectionTransfer",
                                 g_variant_new ("(su@a{sv})",
                                                mime_type,
                                                transfer_serial,
                                                options),
                                 NULL);
}

static MetaRemotePlatformClipboard *
meta_remote_platform_clipboard_new (MetaRemotePlatformSession  *session,
                                    GError                    **error)
{
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  g_autoptr (MetaRemotePlatformClipboard) clipboard = NULL;
  MetaDBusFdoRemoteDesktop1Clipboard *interface;

  clipboard = g_object_new (META_TYPE_REMOTE_PLATFORM_CLIPBOARD, NULL);

  clipboard->session = session;
  clipboard->clipboard = meta_clipboard_session_new (backend,
                                                     NULL,
                                                     NULL,
                                                     NULL,
                                                     error);
  if (!clipboard->clipboard)
    return FALSE;

  g_signal_connect (clipboard->clipboard, "owner-changed",
                    G_CALLBACK (on_clipboard_owner_changed), clipboard);
  g_signal_connect (clipboard->clipboard, "transfer",
                    G_CALLBACK (on_clipboard_transfer), clipboard);

  if (!meta_clipboard_session_enable (clipboard->clipboard, NULL, error))
    return NULL;

  interface = META_DBUS_FDO_REMOTE_DESKTOP1_CLIPBOARD (clipboard);
  meta_dbus_fdo_remote_desktop1_clipboard_set_version (
    interface, REMOTE_DESKTOP1_CLIPBOARD_API_VERSION);

  if (!g_dbus_interface_skeleton_export (G_DBUS_INTERFACE_SKELETON (clipboard),
                                         session->connection,
                                         session->object_path,
                                         error))
    return NULL;

  return g_steal_pointer (&clipboard);
}

static gboolean
keymap_control_handle_destroy (MetaDBusFdoRemoteDesktop1KeymapControl *skeleton,
                               GDBusMethodInvocation               *invocation)
{
  MetaRemotePlatformKeymapControl *keymap_control =
    META_REMOTE_PLATFORM_KEYMAP_CONTROL (skeleton);

  g_clear_object (&keymap_control->session->keymap_control);

  meta_dbus_fdo_remote_desktop1_keymap_control_complete_destroy (skeleton,
                                                                 invocation);
  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static void
update_current_keymap (MetaRemotePlatformKeymapControl *keymap_control)
{
  MetaRemotePlatformSession *session = keymap_control->session;
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  ClutterSeat *seat = meta_backend_get_default_seat (backend);
  ClutterKeymap *keymap;
  MetaKeymapDescription *keymap_description;
  GVariantBuilder builder;
  const char *layout_name;
  MetaRemotePlatformKeymapSource source;

  keymap = clutter_seat_get_keymap (seat);
  keymap_description = meta_backend_get_keymap_description (backend);

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sv}"));

  layout_name = clutter_keymap_get_current_display_name (keymap);
  if (layout_name)
    {
      g_variant_builder_add (&builder, "{sv}",
                             "name", g_variant_new_string (layout_name));
    }

  if (keymap_description == keymap_control->keymap_description)
    source = META_REMOTE_PLATFORM_KEYMAP_SOURCE_SESSION;
  else
    source = META_REMOTE_PLATFORM_KEYMAP_SOURCE_EXTERNAL;
  g_variant_builder_add (&builder, "{sv}",
                         "source", g_variant_new_uint32 (source));

  meta_dbus_fdo_remote_desktop1_keymap_control_set_current_keymap (
    META_DBUS_FDO_REMOTE_DESKTOP1_KEYMAP_CONTROL (keymap_control),
    g_variant_builder_end (&builder));
}

typedef struct _SetKeymapData
{
  MetaRemotePlatformKeymapControl *keymap_control;
  GDBusMethodInvocation *invocation;
} SetKeymapData;

static void
set_keymap_data_free (gpointer user_data)
{
  SetKeymapData *data = user_data;

  g_free (data);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC (SetKeymapData, set_keymap_data_free)

static void
set_keymap_cb (GObject      *source_object,
               GAsyncResult *result,
               gpointer      user_data)
{
  MetaBackend *backend = META_BACKEND (source_object);
  g_autoptr (SetKeymapData) data = user_data;
  MetaRemotePlatformKeymapControl *keymap_control = data->keymap_control;
  MetaDBusFdoRemoteDesktop1KeymapControl *skeleton =
    META_DBUS_FDO_REMOTE_DESKTOP1_KEYMAP_CONTROL (keymap_control);
  g_autoptr (GError) error = NULL;

  if (!meta_backend_set_keymap_finish (backend, result, &error))
    {
      g_dbus_method_invocation_return_gerror (data->invocation, error);
      return;
    }

  meta_dbus_fdo_remote_desktop1_keymap_control_complete_set_keymap (
    skeleton,
    data->invocation,
    NULL);

  update_current_keymap (keymap_control);
}

static void
reset_keymap_cb (GObject      *source_object,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  MetaBackend *backend = META_BACKEND (source_object);
  g_autoptr (SetKeymapData) data = user_data;
  MetaRemotePlatformKeymapControl *keymap_control = data->keymap_control;
  MetaDBusFdoRemoteDesktop1KeymapControl *skeleton =
    META_DBUS_FDO_REMOTE_DESKTOP1_KEYMAP_CONTROL (keymap_control);
  g_autoptr (GError) error = NULL;

  if (!meta_backend_reset_keymap_finish (backend, result, &error))
    {
      g_dbus_method_invocation_return_gerror (data->invocation, error);
      return;
    }

  g_clear_pointer (&keymap_control->keymap_description,
                   meta_keymap_description_unref);

  meta_dbus_fdo_remote_desktop1_keymap_control_complete_set_keymap (
    skeleton,
    data->invocation,
    NULL);

  update_current_keymap (keymap_control);
}

static gboolean
verify_keymap_format (uint32_t keymap_format)
{
  switch (keymap_format)
    {
    case META_REMOTE_PLATFORM_XKB_KEYMAP_FORMAT_XKB_V1:
    case META_REMOTE_PLATFORM_XKB_KEYMAP_FORMAT_XKB_V2:
      return TRUE;
    }
  return FALSE;
}

static gboolean
keymap_control_handle_set_keymap (MetaDBusFdoRemoteDesktop1KeymapControl *skeleton,
                                  GDBusMethodInvocation                  *invocation,
                                  GUnixFDList                            *fd_list_in,
                                  GVariant                               *arg_options)
{
  MetaRemotePlatformKeymapControl *keymap_control =
    META_REMOTE_PLATFORM_KEYMAP_CONTROL (skeleton);
  MetaRemotePlatformSession *session = keymap_control->session;
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  uint32_t keymap_type = UINT32_MAX;
  uint32_t keymap_format = UINT32_MAX;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) keymap_handle = NULL;
  g_autoptr (MetaSealedFd) sealed_keymap = NULL;
  g_autoptr (MetaKeymapDescription) keymap_description = NULL;
  uint32_t layout_index = 0;
  gboolean lock_keymap;
  SetKeymapData *data;

  if (!g_variant_lookup (arg_options, "keymap-type", "u", &keymap_type))
    {
      data = g_new0 (SetKeymapData, 1);
      data->keymap_control = keymap_control;
      data->invocation = invocation;

      meta_backend_reset_keymap_async (backend,
                                       keymap_control->keymap_owner,
                                       keymap_control->cancellable,
                                       reset_keymap_cb,
                                       data);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  g_variant_lookup (arg_options, "xkb-keymap-format", "u", &keymap_format);

  if (!verify_keymap_format (keymap_format))
    {
      g_dbus_method_invocation_return_error (invocation,
                                             G_DBUS_ERROR,
                                             G_DBUS_ERROR_INVALID_ARGS,
                                             "Invalid keymap format");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  if (!((1 << keymap_format) & SUPPORTED_XKB_KEYMAP_FORMATS))
    {
      g_dbus_method_invocation_return_error (invocation,
                                             G_DBUS_ERROR,
                                             G_DBUS_ERROR_NOT_SUPPORTED,
                                             "Non-supported keymap format");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  keymap_handle = g_variant_lookup_value (arg_options, "xkb-keymap",
                                          G_VARIANT_TYPE_HANDLE);
  if (!keymap_handle)
    {
      g_dbus_method_invocation_return_error (invocation,
                                             G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "No keymap handle");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  sealed_keymap = meta_sealed_fd_new_from_handle (keymap_handle,
                                                  fd_list_in,
                                                  &error);

  g_variant_lookup (arg_options, "xkb-keymap-layout-index", "u", &layout_index);

  keymap_description = meta_keymap_description_new_from_fd (sealed_keymap,
                                                            keymap_format);
  if (g_variant_lookup (arg_options, "lock-keymap", "b", &lock_keymap) &&
      lock_keymap)
    meta_keymap_description_lock (keymap_description, keymap_control->keymap_owner);
  else
    meta_keymap_description_unlock (keymap_description, keymap_control->keymap_owner);

  data = g_new0 (SetKeymapData, 1);
  data->keymap_control = keymap_control;
  data->invocation = invocation;

  g_clear_pointer (&keymap_control->keymap_description,
                   meta_keymap_description_unref);
  keymap_control->keymap_description =
    meta_keymap_description_ref (keymap_description);

  meta_backend_set_keymap_async (backend,
                                 keymap_description,
                                 layout_index,
                                 keymap_control->cancellable,
                                 set_keymap_cb,
                                 data);

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static void
set_keymap_layout_index_cb (GObject      *source_object,
                            GAsyncResult *result,
                            gpointer      user_data)
{
  MetaBackend *backend = META_BACKEND (source_object);
  g_autoptr (SetKeymapData) data = user_data;
  MetaDBusFdoRemoteDesktop1KeymapControl *skeleton =
    META_DBUS_FDO_REMOTE_DESKTOP1_KEYMAP_CONTROL (data->keymap_control);
  g_autoptr (GError) error = NULL;

 if (!meta_backend_set_keymap_finish (backend, result, &error))
   {
     g_dbus_method_invocation_return_gerror (data->invocation, error);
     return;
   }

 meta_dbus_fdo_remote_desktop1_keymap_control_complete_set_keymap_layout_index (
   skeleton,
   data->invocation);
}

static gboolean
keymap_control_handle_set_keymap_layout_index (MetaDBusFdoRemoteDesktop1KeymapControl *skeleton,
                                               GDBusMethodInvocation                  *invocation,
                                               guint                                   layout_index)
{
  MetaRemotePlatformKeymapControl *keymap_control =
    META_REMOTE_PLATFORM_KEYMAP_CONTROL (skeleton);
  MetaRemotePlatformSession *session = keymap_control->session;
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  MetaKeymapDescription *keymap_description;
  SetKeymapData *data;

  keymap_description = meta_backend_get_keymap_description (backend);

  if (!keymap_control->keymap_description ||
      keymap_description != keymap_control->keymap_description)
    {
      g_dbus_method_invocation_return_error (invocation,
                                             G_DBUS_ERROR,
                                             G_DBUS_ERROR_FAILED,
                                             "Invalid current keymap");
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  data = g_new0 (SetKeymapData, 1);
  data->keymap_control = keymap_control;
  data->invocation = invocation;

  meta_backend_set_keymap_async (backend,
                                 keymap_control->keymap_description,
                                 layout_index,
                                 keymap_control->cancellable,
                                 set_keymap_layout_index_cb,
                                 data);

  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static void
meta_dbus_fdo_remote_desktop1_keymap_control_init_iface (MetaDBusFdoRemoteDesktop1KeymapControlIface *iface)
{
  iface->handle_destroy = keymap_control_handle_destroy;
  iface->handle_set_keymap = keymap_control_handle_set_keymap;
  iface->handle_set_keymap_layout_index = keymap_control_handle_set_keymap_layout_index;
}

static void
meta_remote_platform_keymap_control_finalize (GObject *object)
{
  MetaRemotePlatformKeymapControl *keymap_control =
    META_REMOTE_PLATFORM_KEYMAP_CONTROL (object);
  MetaRemotePlatformSession *session = keymap_control->session;
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  ClutterSeat *seat = meta_backend_get_default_seat (backend);
  ClutterKeymap *keymap = clutter_seat_get_keymap (seat);

  g_cancellable_cancel (keymap_control->cancellable);
  g_clear_object (&keymap_control->cancellable);

  g_clear_pointer (&keymap_control->keymap_owner,
                   meta_keymap_description_owner_unref);
  g_clear_pointer (&keymap_control->keymap_description,
                   meta_keymap_description_unref);

  g_clear_signal_handler (&keymap_control->keymap_changed_handler_id,
                          backend);
  g_clear_signal_handler (&keymap_control->keymap_layout_group_changed_handler_id,
                          backend);
  g_clear_signal_handler (&keymap_control->keymap_state_changed_handler_id,
                          keymap);

  g_dbus_interface_skeleton_unexport (G_DBUS_INTERFACE_SKELETON (object));

  G_OBJECT_CLASS (meta_remote_platform_keymap_control_parent_class)->finalize (object);
}

static void
meta_remote_platform_keymap_control_class_init (MetaRemotePlatformKeymapControlClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = meta_remote_platform_keymap_control_finalize;
}

static void
meta_remote_platform_keymap_control_init (MetaRemotePlatformKeymapControl *keymap_control)
{
  keymap_control->cancellable = g_cancellable_new ();
}

static MetaRemotePlatformKeymapControl *
meta_remote_platform_keymap_control_new (MetaRemotePlatformSession  *session,
                                         GError                    **error)
{
  MetaBackend *backend =
    meta_dbus_session_manager_get_backend (session->session_manager);
  ClutterSeat *seat = meta_backend_get_default_seat (backend);
  ClutterKeymap *keymap = clutter_seat_get_keymap (seat);
  g_autoptr (MetaRemotePlatformKeymapControl) keymap_control = NULL;
  MetaDBusFdoRemoteDesktop1KeymapControl *interface;
  GVariantBuilder capabilities_builder;
  GVariantBuilder keymap_types_builder;
  GVariantBuilder xkb_keymap_formats_builder;

  keymap_control = g_object_new (META_TYPE_REMOTE_PLATFORM_KEYMAP_CONTROL, NULL);
  keymap_control->session = session;

  keymap_control->keymap_owner = meta_keymap_description_owner_new ();

  interface = META_DBUS_FDO_REMOTE_DESKTOP1_KEYMAP_CONTROL (keymap_control);
  meta_dbus_fdo_remote_desktop1_keymap_control_set_version (
    interface, REMOTE_DESKTOP1_KEYMAP_CONTROL_API_VERSION);

  g_variant_builder_init (&capabilities_builder, G_VARIANT_TYPE ("a{sv}"));

  g_variant_builder_init (&keymap_types_builder, G_VARIANT_TYPE ("au"));
  g_variant_builder_add (&keymap_types_builder, "u",
                         META_REMOTE_PLATFORM_KEYMAP_TYPE_XKB);
  g_variant_builder_add (&capabilities_builder, "{sv}",
                         "supported-keymap-types",
                         g_variant_builder_end (&keymap_types_builder));

  g_variant_builder_init (&xkb_keymap_formats_builder, G_VARIANT_TYPE ("au"));
  g_variant_builder_add (&xkb_keymap_formats_builder, "u",
                         META_REMOTE_PLATFORM_XKB_KEYMAP_FORMAT_XKB_V1);
  g_variant_builder_add (&capabilities_builder, "{sv}",
                         "supported-xkb-keymap-formats",
                         g_variant_builder_end (&xkb_keymap_formats_builder));
  meta_dbus_fdo_remote_desktop1_keymap_control_set_keymap_capabilities (
    interface,
    g_variant_builder_end (&capabilities_builder));

  keymap_control->keymap_changed_handler_id =
    g_signal_connect_swapped (backend, "keymap-changed",
                              G_CALLBACK (update_current_keymap), keymap_control);
  keymap_control->keymap_layout_group_changed_handler_id =
    g_signal_connect_swapped (backend, "keymap-layout-group-changed",
                              G_CALLBACK (update_current_keymap), keymap_control);
  keymap_control->keymap_state_changed_handler_id =
    g_signal_connect_swapped (keymap, "state-changed",
                              G_CALLBACK (update_current_keymap), keymap_control);
  update_current_keymap (keymap_control);

  if (!g_dbus_interface_skeleton_export (G_DBUS_INTERFACE_SKELETON (keymap_control),
                                         session->connection,
                                         session->object_path,
                                         error))
    return NULL;

  return g_steal_pointer (&keymap_control);
}

void
meta_remote_platform_session_monitor_removed (MetaRemotePlatformSession *session,
                                              const char                *object_path)
{
  g_dbus_object_manager_server_unexport (session->object_manager, object_path);
}
