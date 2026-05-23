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

#include "meta-test/meta-context-test.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-wayland-test-driver.h"
#include "tests/meta-wayland-test-utils.h"
#include "meta/meta-cursor-tracker.h"
#include "backends/meta-cursor-renderer.h"
#include "backends/meta-cursor-xcursor.h"
#include "wayland/meta-cursor-wayland.h"
#include "cogl/cogl.h"

static MetaContext *test_context;
static MetaWaylandTestDriver *test_driver;
static MetaVirtualMonitor *virtual_monitor;

typedef enum
{
  POPUP_CURSOR_METHOD_WL_SURFACE,
  POPUP_CURSOR_METHOD_CURSOR_SHAPE,
} PopupCursorMethod;

static void
wait_for_sync_point (unsigned int sync_point)
{
  meta_wayland_test_driver_wait_for_sync_point (test_driver, sync_point);
}

static void
emit_sync_event (unsigned int sync_point)
{
  meta_wayland_test_driver_emit_sync_event (test_driver, sync_point);
}

static void
meta_test_wayland_popup_cursor (gconstpointer data)
{
  PopupCursorMethod method = GPOINTER_TO_INT (data);
  MetaWaylandTestClient *wayland_test_client;
  MetaWindow *window;
  MetaBackend *backend;
  ClutterSeat *seat;
  g_autoptr (ClutterVirtualInputDevice) virtual_pointer = NULL;
  MtkRectangle buffer_rect;
  MetaCursorTracker *cursor_tracker;
  MetaCursorRenderer *cursor_renderer;
  ClutterCursor *cursor;

  backend = meta_context_get_backend (test_context);
  seat = meta_backend_get_default_seat (backend);
  cursor_tracker = meta_backend_get_cursor_tracker (backend);
  virtual_pointer = clutter_seat_create_virtual_device (seat, CLUTTER_POINTER_DEVICE);

  if (method == POPUP_CURSOR_METHOD_CURSOR_SHAPE)
    wayland_test_client = meta_wayland_test_client_new_with_args (test_context,
                                                                  "popup-cursor",
                                                                  "cursor-shape",
                                                                  NULL);
  else
    wayland_test_client = meta_wayland_test_client_new (test_context, "popup-cursor");

  window = meta_wait_for_client_window (test_context, "popup-cursor-toplevel");
  g_assert_nonnull (window);
  meta_wait_for_window_shown (window);
  meta_wait_for_effects (window);

  meta_window_move_frame (window, FALSE, 0, 0);
  meta_window_get_frame_rect (window, &buffer_rect);

  /* Move pointer into the window */
  clutter_virtual_input_device_notify_absolute_motion (virtual_pointer,
                                                       g_get_monotonic_time (),
                                                       buffer_rect.x + 10,
                                                       buffer_rect.y + 10);
  wait_for_sync_point (0);

  /* Mouse click, generating a valid serial for popup grab */
  clutter_virtual_input_device_notify_button (virtual_pointer,
                                              g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY,
                                              CLUTTER_BUTTON_STATE_PRESSED);
  clutter_virtual_input_device_notify_button (virtual_pointer,
                                              g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY,
                                              CLUTTER_BUTTON_STATE_RELEASED);
  wait_for_sync_point (1);

  /* Verify the cursor was set by client */
  cursor_renderer = meta_backend_get_cursor_renderer (backend);
  cursor = meta_cursor_renderer_get_cursor (cursor_renderer);
  g_assert_nonnull (cursor);

  if (method == POPUP_CURSOR_METHOD_CURSOR_SHAPE)
    {
      g_assert_true (META_IS_CURSOR_XCURSOR (cursor));
      g_assert_cmpint (meta_cursor_xcursor_get_cursor (META_CURSOR_XCURSOR (cursor)),
                       ==,
                       CLUTTER_CURSOR_CROSSHAIR);
    }
  else
    {
      CoglTexture *cursor_texture;
      uint8_t cursor_pixels[32 * 32 * 4];
      int read_len;

      g_assert_true (META_IS_CURSOR_WAYLAND (cursor));

      cursor_texture = meta_cursor_tracker_get_sprite (cursor_tracker);
      g_assert_nonnull (cursor_texture);
      g_assert_cmpint (cogl_texture_get_width (cursor_texture), ==, 32);
      g_assert_cmpint (cogl_texture_get_height (cursor_texture), ==, 32);

      read_len = cogl_texture_get_data (cursor_texture,
                                        COGL_PIXEL_FORMAT_RGBA_8888_PRE,
                                        32 * 4,
                                        cursor_pixels);
      g_assert_cmpint (read_len, >, 0);

      g_assert_cmpint (cursor_pixels[0], ==, 0xff);
      g_assert_cmpint (cursor_pixels[1], ==, 0x00);
      g_assert_cmpint (cursor_pixels[2], ==, 0x00);
      g_assert_cmpint (cursor_pixels[3], ==, 0xff);
    }

  emit_sync_event (0);
  meta_wayland_test_client_finish (wayland_test_client);
}

static void
on_before_tests (void)
{
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (test_context);

  test_driver = meta_wayland_test_driver_new (compositor);
  virtual_monitor = meta_create_test_monitor (test_context,
                                              400, 400, 60.0);
}

static void
on_after_tests (void)
{
  g_clear_object (&test_driver);
  g_clear_object (&virtual_monitor);
}

static void
init_tests (void)
{
  g_test_add_data_func ("/wayland/popup-cursor/wl-surface",
                        GINT_TO_POINTER (POPUP_CURSOR_METHOD_WL_SURFACE),
                        meta_test_wayland_popup_cursor);
  g_test_add_data_func ("/wayland/popup-cursor/cursor-shape",
                        GINT_TO_POINTER (POPUP_CURSOR_METHOD_CURSOR_SHAPE),
                        meta_test_wayland_popup_cursor);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (MetaContext) context = NULL;

  context = meta_create_test_context (META_CONTEXT_TEST_TYPE_HEADLESS,
                                      META_CONTEXT_TEST_FLAG_NO_X11 |
                                      META_CONTEXT_TEST_FLAG_TEST_CLIENT);
  g_assert_true (meta_context_configure (context, &argc, &argv, NULL));

  test_context = context;

  init_tests ();

  g_signal_connect (context, "before-tests",
                    G_CALLBACK (on_before_tests), NULL);
  g_signal_connect (context, "after-tests",
                    G_CALLBACK (on_after_tests), NULL);

  return meta_context_test_run_tests (META_CONTEXT_TEST (context),
                                      META_TEST_RUN_FLAG_CAN_SKIP);
}
