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

#pragma once

#include "backends/meta-backend-types.h"

#include "meta-dbus-fdo-remote-desktop.h"

#define META_TYPE_REMOTE_PLATFORM_MONITOR (meta_remote_platform_monitor_get_type ())
G_DECLARE_FINAL_TYPE (MetaRemotePlatformMonitor,
                      meta_remote_platform_monitor,
                      META, REMOTE_PLATFORM_MONITOR,
                      MetaDBusFdoRemoteDesktop1MonitorSkeleton)

MetaRemotePlatformMonitor * meta_remote_platform_monitor_new (MetaRemotePlatformSession  *session,
                                                              MetaMonitor                *monitor,
                                                              MetaVirtualMonitor         *virtual_monitor,
                                                              GError                    **error);

void meta_remote_platform_monitor_destroy (MetaRemotePlatformMonitor *monitor);

const char * meta_remote_platform_monitor_get_object_path (MetaRemotePlatformMonitor *monitor);

GDBusObjectSkeleton * meta_remote_platform_monitor_get_object_skeleton (MetaRemotePlatformMonitor *monitor);
