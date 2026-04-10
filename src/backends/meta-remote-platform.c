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

#include "backends/meta-remote-platform.h"

#include "backends/meta-remote-platform-session.h"

#include "meta-dbus-fdo-remote-desktop.h"

#define REMOTE_DESKTOP1_DBUS_SERVICE "org.freedesktop.RemoteDesktop1"
#define REMOTE_DESKTOP1_DBUS_PATH "/org/freedesktop/RemoteDesktop1"
#define REMOTE_DESKTOP1_API_VERSION 1

#define ACCESS_MODE_HEADLESS 1
#define ACCESS_MODE_HYBRID 2

struct _MetaRemotePlatform
{
  MetaDbusSessionManager parent;
};

G_DEFINE_TYPE (MetaRemotePlatform, meta_remote_platform,
               META_TYPE_DBUS_SESSION_MANAGER)

static gboolean
handle_create_session (MetaDBusFdoRemoteDesktop1 *skeleton,
                       GDBusMethodInvocation     *invocation,
                       GVariant                  *arg_options,
                       GVariant                  *arg_session_options,
                       MetaRemotePlatform        *remote_platform)
{
  MetaDbusSessionManager *session_manager =
    META_DBUS_SESSION_MANAGER (remote_platform);
  MetaDbusSession *dbus_session;
  g_autoptr (GError) error = NULL;
  const char *session_path;

  dbus_session =
    meta_dbus_session_manager_create_session (session_manager,
                                              invocation,
                                              &error,
                                              NULL);
  if (!dbus_session)
    {
      g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR,
                                                     G_DBUS_ERROR_FAILED,
                                                     error->message);
      return G_DBUS_METHOD_INVOCATION_HANDLED;
    }

  session_path = meta_dbus_session_get_object_path (dbus_session);
  meta_dbus_fdo_remote_desktop1_complete_create_session (skeleton,
                                                         invocation,
                                                         session_path);
  return G_DBUS_METHOD_INVOCATION_HANDLED;
}

static void
meta_remote_platform_constructed (GObject *object)
{
  MetaRemotePlatform *remote_platform = META_REMOTE_PLATFORM (object);
  MetaDbusSessionManager *session_manager =
    META_DBUS_SESSION_MANAGER (remote_platform);
  GDBusInterfaceSkeleton *interface_skeleton =
    meta_dbus_session_manager_get_interface_skeleton (session_manager);
  MetaDBusFdoRemoteDesktop1 *interface =
    META_DBUS_FDO_REMOTE_DESKTOP1 (interface_skeleton);
  GVariantBuilder access_modes_builder;
  GVariant *access_modes;

  g_signal_connect (interface, "handle-create-session",
                    G_CALLBACK (handle_create_session), remote_platform);

  g_variant_builder_init (&access_modes_builder, G_VARIANT_TYPE ("au"));
  g_variant_builder_add (&access_modes_builder, "u", ACCESS_MODE_HEADLESS);
  access_modes = g_variant_builder_end (&access_modes_builder);
  meta_dbus_fdo_remote_desktop1_set_access_modes (interface, access_modes);

  meta_dbus_fdo_remote_desktop1_set_version (interface,
                                         REMOTE_DESKTOP1_API_VERSION);

  G_OBJECT_CLASS (meta_remote_platform_parent_class)->constructed (object);
}

static void
meta_remote_platform_class_init (MetaRemotePlatformClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = meta_remote_platform_constructed;
}

static void
meta_remote_platform_init (MetaRemotePlatform *remote_platform)
{
}

MetaRemotePlatform *
meta_remote_platform_new (MetaBackend *backend)
{
  MetaRemotePlatform *remote_platform;
  g_autoptr (MetaDBusFdoRemoteDesktop1) skeleton = NULL;

  skeleton = meta_dbus_fdo_remote_desktop1_skeleton_new ();
  remote_platform =
    g_object_new (META_TYPE_REMOTE_PLATFORM,
                  "backend", backend,
                  "service-name", REMOTE_DESKTOP1_DBUS_SERVICE,
                  "service-path", REMOTE_DESKTOP1_DBUS_PATH,
                  "session-gtype", META_TYPE_REMOTE_PLATFORM_SESSION,
                  "interface-skeleton", skeleton,
                  NULL);

  return remote_platform;
}

gboolean
meta_remote_platform_is_enabled (MetaRemotePlatform *remote_platform)
{
  MetaDbusSessionManager *session_manager =
    META_DBUS_SESSION_MANAGER (remote_platform);

  return meta_dbus_session_manager_is_enabled (session_manager);
}
