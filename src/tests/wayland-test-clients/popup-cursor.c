/*
 * Copyright (C) 2026 Canonical Ltd.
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
 * Author: Alessandro Astone <alessandro.astone@canonical.com>
 */

#include "config.h"

#include <glib.h>
#include <wayland-client.h>

#include "wayland-test-client-utils.h"

static gboolean cursor_set = FALSE;
static uint32_t button_press_serial = 0;
static gboolean use_cursor_shape = FALSE;

static void
draw_popup (WaylandSurface *popup)
{
  draw_surface (popup->display, popup->wl_surface, 100, 100, 0xff005500);
  wl_surface_damage_buffer (popup->wl_surface, 0, 0, 100, 100);
}

static void
draw_cursor (WaylandDisplay    *display,
             struct wl_surface *cursor_surface)
{
  draw_surface (display, cursor_surface, 32, 32, 0xffff0000);
  wl_surface_damage_buffer (cursor_surface, 0, 0, 32, 32);
}

static void
handle_popup_xdg_surface_configure (void               *data,
                                    struct xdg_surface *xdg_surface,
                                    uint32_t            serial)
{
  WaylandSurface *popup = data;

  draw_popup (popup);
  xdg_surface_ack_configure (xdg_surface, serial);
  wl_surface_commit (popup->wl_surface);
}

static const struct xdg_surface_listener xdg_surface_listener = {
  handle_popup_xdg_surface_configure,
};

static void
on_toplevel_pointer_enter (WaylandSurface    *surface,
                           struct wl_pointer *pointer,
                           uint32_t           serial)
{
  test_driver_sync_point (surface->display->test_driver, 0, NULL);
}

static void
on_popup_pointer_enter (WaylandSurface    *surface,
                        struct wl_pointer *pointer,
                        uint32_t           serial)
{
  WaylandDisplay *display = surface->display;

  if (use_cursor_shape)
    {
      struct wp_cursor_shape_device_v1 *cursor_shape_device;

      g_assert_nonnull (display->cursor_shape_mgr);
      cursor_shape_device =
        wp_cursor_shape_manager_v1_get_pointer (display->cursor_shape_mgr,
                                                pointer);
      wp_cursor_shape_device_v1_set_shape (cursor_shape_device,
                                           serial,
                                           WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR);
      wp_cursor_shape_device_v1_destroy (cursor_shape_device);
    }
  else
    {
      struct wl_surface *cursor_surface;

      cursor_surface = wl_compositor_create_surface (display->compositor);
      draw_cursor (display, cursor_surface);
      wl_surface_commit (cursor_surface);
      wl_pointer_set_cursor (pointer, serial, cursor_surface, 0, 0);
    }

  cursor_set = TRUE;
  test_driver_sync_point (display->test_driver, 1, NULL);
}

static void
on_toplevel_button_event (WaylandSurface    *surface,
                          struct wl_pointer *pointer,
                          uint32_t           serial,
                          uint32_t           button,
                          gboolean           state)
{
  if (state)
    button_press_serial = serial;
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (WaylandDisplay) display = NULL;
  g_autoptr (WaylandSurface) toplevel = NULL;
  g_autoptr (WaylandSurface) popup = NULL;
  struct xdg_positioner *positioner;
  struct xdg_surface *popup_xdg_surface;
  struct xdg_popup *xdg_popup;
  WaylandDisplayCapabilities caps;

  use_cursor_shape = argc > 1 && g_strcmp0 (argv[1], "cursor-shape") == 0;

  caps = WAYLAND_DISPLAY_CAPABILITY_TEST_DRIVER;
  if (use_cursor_shape)
    caps |= WAYLAND_DISPLAY_CAPABILITY_CURSOR_SHAPE_V2;

  display = wayland_display_new (caps);

  /* Create toplevel */
  toplevel = wayland_surface_new (display, "popup-cursor-toplevel", 200, 200, 0xff00ffff);
  g_signal_connect (toplevel, "pointer-enter",
                    G_CALLBACK (on_toplevel_pointer_enter), NULL);
  g_signal_connect (toplevel, "button-event",
                    G_CALLBACK (on_toplevel_button_event), NULL);
  wl_surface_commit (toplevel->wl_surface);

  /* Wait for button press to capture serial for popup grab */
  while (button_press_serial == 0)
    wayland_display_dispatch (display);

  /* Create popup */
  popup = wayland_surface_new_unassigned (display);
  g_signal_connect (popup, "pointer-enter",
                    G_CALLBACK (on_popup_pointer_enter), NULL);

  popup_xdg_surface = xdg_wm_base_get_xdg_surface (display->xdg_wm_base,
                                                   popup->wl_surface);
  xdg_surface_add_listener (popup_xdg_surface, &xdg_surface_listener, popup);

  positioner = xdg_wm_base_create_positioner (display->xdg_wm_base);
  xdg_positioner_set_size (positioner, 100, 100);
  xdg_positioner_set_anchor_rect (positioner, 0, 0, 1, 1);
  xdg_positioner_set_anchor (positioner, XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT);
  xdg_positioner_set_gravity (positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);

  xdg_popup = xdg_surface_get_popup (popup_xdg_surface, toplevel->xdg_surface,
                                     positioner);
  xdg_popup_grab (xdg_popup, display->wl_seat, button_press_serial);
  wl_surface_commit (popup->wl_surface);
  xdg_positioner_destroy (positioner);

  while (!cursor_set)
    wayland_display_dispatch (display);

  wait_for_sync_event (display, 0);
  return EXIT_SUCCESS;
}
