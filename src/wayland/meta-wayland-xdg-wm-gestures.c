/*
 * Wayland Support
 *
 * Copyright (C) 2023 Red Hat, Inc.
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
 * Author: Carlos Garnacho <carlosg@gnome.org>
 */

#include "config.h"

#include "wayland/meta-wayland-xdg-wm-gestures.h"

#include "core/window-private.h"
#include "wayland/meta-wayland-private.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland-versions.h"
#include "wayland/meta-wayland-xdg-shell.h"

#include "xdg-wm-gestures-v1-server-protocol.h"

struct _MetaWaylandXdgWmGestures
{
  GObject parent;

  struct wl_resource *resource;

  MetaWaylandSurface *surface;
  gulong surface_destroy_handler_id;
};

G_DEFINE_TYPE (MetaWaylandXdgWmGestures, meta_wayland_xdg_wm_gestures, G_TYPE_OBJECT)

static void
xdg_wm_gestures_destroy (struct wl_client   *client,
                         struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
handle_titlebar_gesture (MetaWaylandXdgWmGestures       *xdg_wm_gestures,
                         MetaWindow                     *window,
                         enum xdg_wm_gestures_v1_action  gesture_action,
                         float                           x,
                         float                           y)
{
  GDesktopTitlebarAction action = G_DESKTOP_TITLEBAR_ACTION_NONE;
  MetaWindowConfig *config = window->config;

  switch (gesture_action)
    {
    case XDG_WM_GESTURES_V1_ACTION_DOUBLE_CLICK:
      action = meta_prefs_get_action_double_click_titlebar ();
      break;
    case XDG_WM_GESTURES_V1_ACTION_RIGHT_CLICK:
      action = meta_prefs_get_action_right_click_titlebar ();
      break;
    case XDG_WM_GESTURES_V1_ACTION_MIDDLE_CLICK:
      action = meta_prefs_get_action_middle_click_titlebar ();
      break;
    default:
      wl_resource_post_error (xdg_wm_gestures->resource,
                              XDG_WM_GESTURES_V1_ERROR_INVALID_INPUT,
                              "Invalid action passed");
      break;
    }

  switch (action)
    {
    case G_DESKTOP_TITLEBAR_ACTION_TOGGLE_MAXIMIZE:
      if (!window->has_maximize_func)
        break;

      if (meta_window_is_maximized (window))
        meta_window_unmaximize (window);
      else
        meta_window_maximize (window);
      break;

    case G_DESKTOP_TITLEBAR_ACTION_TOGGLE_MAXIMIZE_HORIZONTALLY:
      if (!window->has_maximize_func)
        break;

      if (meta_window_config_is_maximized_horizontally (config))
        meta_window_set_unmaximize_flags (window, META_MAXIMIZE_HORIZONTAL);
      else
        meta_window_set_maximize_flags (window, META_MAXIMIZE_HORIZONTAL);
      break;

    case G_DESKTOP_TITLEBAR_ACTION_TOGGLE_MAXIMIZE_VERTICALLY:
      if (!window->has_maximize_func)
        break;

      if (meta_window_config_is_maximized_vertically (config))
        meta_window_set_unmaximize_flags (window, META_MAXIMIZE_VERTICAL);
      else
        meta_window_set_maximize_flags (window, META_MAXIMIZE_VERTICAL);
      break;

    case G_DESKTOP_TITLEBAR_ACTION_MINIMIZE:
      if (!window->has_minimize_func)
        break;

      meta_window_minimize (window);
      break;

    case G_DESKTOP_TITLEBAR_ACTION_LOWER:
      {
        uint32_t timestamp;

        timestamp = meta_display_get_current_time_roundtrip (window->display);
        meta_window_lower_with_transients (window, timestamp);
      }
      break;

    case G_DESKTOP_TITLEBAR_ACTION_MENU:
      meta_window_show_menu (window, META_WINDOW_MENU_WM, (int) x, (int) y);
      break;

    default:
      break;
    }
}

static void
xdg_wm_gestures_action (struct wl_client   *client,
                        struct wl_resource *resource,
                        uint32_t            serial,
                        struct wl_resource *seat_resource,
                        uint32_t            gesture_action,
                        uint32_t            location_value)
{
  MetaWaylandXdgWmGestures *xdg_wm_gestures =
    META_WAYLAND_XDG_WM_GESTURES (wl_resource_get_user_data (resource));
  enum xdg_wm_gestures_v1_location location = location_value;
  MetaWaylandSeat *seat;
  MetaWaylandSurface *surface;
  MetaWindow *window;
  float x, y;

  surface = xdg_wm_gestures->surface;
  if (!surface)
    return;

  window = meta_wayland_surface_get_window (surface);
  if (!window)
    return;

  seat = wl_resource_get_user_data (seat_resource);

  if (!meta_wayland_seat_get_grab_info (seat, surface, serial, FALSE,
                                        NULL, NULL, &x, &y))
    return;

  switch (location)
    {
    case XDG_WM_GESTURES_V1_LOCATION_TITLEBAR:
      handle_titlebar_gesture (xdg_wm_gestures, window, gesture_action, x, y);
      break;
    case XDG_WM_GESTURES_V1_LOCATION_MAXIMIZE_BUTTON:
      meta_window_maximize (window);
      break;
    case XDG_WM_GESTURES_V1_LOCATION_MINIMIZE_BUTTON:
      meta_window_minimize (window);
      break;
    case XDG_WM_GESTURES_V1_LOCATION_CLOSE_BUTTON:
      meta_wayland_surface_delete (surface);
      break;
    }
}

static const struct xdg_wm_gestures_v1_interface meta_wayland_xdg_wm_gestures_interface = {
  xdg_wm_gestures_destroy,
  xdg_wm_gestures_action,
};

static void
xdg_wm_gestures_manager_destroy (struct wl_client   *client,
                                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
xdg_wm_gestures_destructor (struct wl_resource *resource)
{
  MetaWaylandXdgWmGestures *xdg_wm_gestures =
    META_WAYLAND_XDG_WM_GESTURES (wl_resource_get_user_data (resource));

  g_clear_signal_handler (&xdg_wm_gestures->surface_destroy_handler_id,
                          xdg_wm_gestures->surface);
}

static void
on_surface_destroy (MetaWaylandSurface       *surface,
                    MetaWaylandXdgWmGestures *xdg_wm_gestures)
{
  xdg_wm_gestures->surface = NULL;
  xdg_wm_gestures->surface_destroy_handler_id = 0;
}

static void
xdg_wm_gestures_manager_get_wm_gestures (struct wl_client   *client,
                                         struct wl_resource *resource,
                                         struct wl_resource *toplevel_resource,
                                         uint32_t            id)
{
  MetaWaylandXdgWmGestures *xdg_wm_gestures;
  MetaWaylandXdgSurface *xdg_surface;
  MetaWaylandSurface *surface;

  xdg_surface = wl_resource_get_user_data (toplevel_resource);
  surface = meta_wayland_surface_role_get_surface (
    META_WAYLAND_SURFACE_ROLE (xdg_surface));

  xdg_wm_gestures = g_object_new (META_TYPE_WAYLAND_XDG_WM_GESTURES, NULL);

  xdg_wm_gestures->resource =
    wl_resource_create (client, &xdg_wm_gestures_v1_interface,
                        wl_resource_get_version (resource), id);
  wl_resource_set_implementation (xdg_wm_gestures->resource,
                                  &meta_wayland_xdg_wm_gestures_interface,
                                  xdg_wm_gestures, xdg_wm_gestures_destructor);

  xdg_wm_gestures->surface = surface;
  xdg_wm_gestures->surface_destroy_handler_id =
    g_signal_connect (surface, "destroy", G_CALLBACK (on_surface_destroy),
                      xdg_wm_gestures);
}

static const struct xdg_wm_gestures_manager_v1_interface
meta_wayland_xdg_wm_gestures_manager_interface = {
  xdg_wm_gestures_manager_destroy,
  xdg_wm_gestures_manager_get_wm_gestures,
};

static void
bind_xdg_wm_gestures_manager (struct wl_client *client,
                              void             *data,
                              uint32_t          version,
                              uint32_t          id)
{
  MetaWaylandCompositor *compositor = META_WAYLAND_COMPOSITOR (data);
  struct wl_resource *resource;

  resource = wl_resource_create (client, &xdg_wm_gestures_manager_v1_interface,
                                 version, id);
  wl_resource_set_implementation (resource,
                                  &meta_wayland_xdg_wm_gestures_manager_interface,
                                  compositor, NULL);
}

static void
meta_wayland_xdg_wm_gestures_init (MetaWaylandXdgWmGestures *xdg_wm_gestures)
{
}

static void
meta_wayland_xdg_wm_gestures_class_init (MetaWaylandXdgWmGesturesClass *klass)
{
}

void
meta_wayland_init_xdg_wm_gestures (MetaWaylandCompositor *compositor)
{
  if (wl_global_create (compositor->wayland_display,
                        &xdg_wm_gestures_manager_v1_interface,
                        META_XDG_WM_GESTURES_MANAGER_V1_VERSION,
                        compositor,
                        bind_xdg_wm_gestures_manager) == NULL)
    g_error ("Failed to register a global xdg-wm-gestures object");
}
