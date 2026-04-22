/*
 * Copyright (C) 2025 Red Hat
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

#pragma once

#include <glib-object.h>

#include "backends/meta-backend-types.h"
#include "core/util-private.h"
#include "meta/meta-remote-access-controller.h"

#include "meta-dbus-fdo-remote-desktop.h"

#define META_TYPE_REMOTE_PLATFORM_SESSION (meta_remote_platform_session_get_type ())
META_EXPORT_TEST
G_DECLARE_FINAL_TYPE (MetaRemotePlatformSession, meta_remote_platform_session,
                      META, REMOTE_PLATFORM_SESSION,
                      MetaDBusFdoRemoteDesktop1SessionSkeleton)

#define META_TYPE_REMOTE_PLATFORM_SESSION_HANDLE (meta_remote_platform_session_handle_get_type ())
G_DECLARE_FINAL_TYPE (MetaRemotePlatformSessionHandle,
                      meta_remote_platform_session_handle,
                      META, REMOTE_PLATFORM_SESSION_HANDLE,
                      MetaRemoteAccessHandle)

META_EXPORT_TEST
MetaEis * meta_remote_platform_session_get_eis (MetaRemotePlatformSession *session);

MetaDbusSessionManager * meta_remote_platform_session_get_session_manager (MetaRemotePlatformSession *session);

const char * meta_remote_platform_session_get_peer_name (MetaRemotePlatformSession *session);

GDBusConnection * meta_remote_platform_session_get_connection (MetaRemotePlatformSession *session);

void meta_remote_platform_session_monitor_removed (MetaRemotePlatformSession *session,
                                                   const char                *object_path);
