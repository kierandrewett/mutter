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

#include <gio/gunixinputstream.h>
#include <glib.h>
#include <libei.h>
#include <linux/input.h>
#include <xkbcommon/xkbcommon.h>

#include "tests/remote-desktop-utils.h"
#include "tests/wayland-test-clients/wayland-test-client-utils.h"

typedef enum
{
  TEST_MODE_REMOTE_DESKTOP,
  TEST_MODE_REMOTE_PLATFORM,
} TestMode;

static RemoteDesktop *remote_desktop;
static ScreenCast *screen_cast;
static Session *session;
static Stream *stream;

static GDataInputStream *stdin_stream;
static TestMode test_mode;

static void
set_true_cb (gboolean *value)
{
  *value = TRUE;
}

static void
emit_after_unbind_test (void)
{
  g_debug ("Binding keyboard capability");
  session_add_seat_capability (session, EI_DEVICE_CAP_KEYBOARD);
  while (!session->keyboard)
    g_main_context_iteration (NULL, TRUE);

  g_debug ("Pressing space");
  ei_device_keyboard_key (session->keyboard, KEY_SPACE, true);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (session->keyboard, KEY_SPACE, false);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());

  g_debug ("Unbinding keyboard capability");
  session_remove_seat_capability (session, EI_DEVICE_CAP_KEYBOARD);

  g_debug ("Pressing Esc");
  ei_device_keyboard_key (session->keyboard, KEY_ESC, true);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (session->keyboard, KEY_ESC, false);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());

  g_debug ("Binding pointer capability");
  session_add_seat_capability (session,
                               EI_DEVICE_CAP_POINTER);
  while (!session->pointer)
    g_main_context_iteration (NULL, TRUE);

  g_debug ("Move pointer");
  ei_device_pointer_motion (session->pointer, 1.0, 1.0);
  ei_device_frame (session->pointer, g_get_monotonic_time ());

  g_debug ("Unbinding pointer capability");
  session_remove_seat_capability (session, EI_DEVICE_CAP_POINTER);

  g_debug ("Move pointer again");
  ei_device_pointer_motion (session->pointer, 1.0, 1.0);
  ei_device_frame (session->pointer, g_get_monotonic_time ());

  while (session->pointer)
    g_main_context_iteration (NULL, TRUE);

  g_debug ("Binding absolute pointer capability");
  session_add_seat_capability (session,
                               EI_DEVICE_CAP_POINTER_ABSOLUTE);
  while (!session->pointer)
    g_main_context_iteration (NULL, TRUE);

  g_debug ("Move absolute pointer");
  ei_device_pointer_motion_absolute (session->pointer, 1.0, 1.0);
  ei_device_frame (session->pointer, g_get_monotonic_time ());

  g_debug ("Unbinding absolute pointer capability");
  session_remove_seat_capability (session, EI_DEVICE_CAP_POINTER_ABSOLUTE);

  g_debug ("Move absolute pointer again");
  ei_device_pointer_motion_absolute (session->pointer, 1.0, 1.0);
  ei_device_frame (session->pointer, g_get_monotonic_time ());

  while (session->pointer)
    g_main_context_iteration (NULL, TRUE);
}

G_GNUC_NULL_TERMINATED
static void
send_command (const char *command,
              ...)
{
  g_autoptr (GStrvBuilder) args_builder = NULL;
  g_auto (GStrv) args = NULL;
  va_list vap;
  g_autofree char *response = NULL;
  g_autoptr (GError) error = NULL;
  g_autofree char *command_line = NULL;

  args_builder = g_strv_builder_new ();
  g_strv_builder_add (args_builder, command);

  va_start (vap, command);
  while (TRUE)
    {
      char *arg;

      arg = va_arg (vap, char *);
      if (!arg)
        break;

      g_strv_builder_add (args_builder, arg);
    }
  va_end (vap);

  args = g_strv_builder_end (args_builder);
  command_line = g_strjoinv (" ", args);

  fprintf (stdout, "%s\n", command_line);
  fflush (stdout);

  response = g_data_input_stream_read_line (stdin_stream, NULL, NULL, &error);
  g_assert_no_error (error);

  g_assert_cmpstr (response, ==, "OK");
}

typedef struct _KeyRecord
{
  uint32_t keycode;
  xkb_keysym_t keysym;
  gboolean pressed;
} KeyRecord;

static void
on_key_event (WaylandSurface     *surface,
              struct wl_keyboard *wl_keyboard,
              uint32_t            serial,
              uint32_t            keycode,
              uint32_t            keysym,
              gboolean            pressed,
              GArray             *recorded)
{
  KeyRecord record = {
    .keycode = keycode,
    .keysym = keysym,
    .pressed = pressed,
  };
  char utf8[10];

  xkb_keysym_to_utf8(keysym, utf8, sizeof(utf8));
  g_debug ("Keycode: %u, keysym: %s (%u)", keycode, utf8, keysym);

  g_array_append_val (recorded, record);
}

static void
keyboard_layout_changed_test (void)
{
  g_autoptr (WaylandDisplay) wayland_display = NULL;
  g_autoptr (WaylandSurface) wayland_surface = NULL;
  g_autoptr (GArray) recorded = NULL;
  struct ei_device *old_keyboard;
  KeyRecord expected_keys[] = {
    { .keycode = KEY_B, .keysym = XKB_KEY_b, .pressed = TRUE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_b, .pressed = FALSE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_x, .pressed = TRUE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_x, .pressed = FALSE, },
  };
  size_t i;

  send_command ("switch_keyboard_layout", "us", "", NULL);

  recorded = g_array_new (FALSE, FALSE, sizeof (KeyRecord));
  wayland_display = wayland_display_new (WAYLAND_DISPLAY_CAPABILITY_NONE);
  wayland_surface = wayland_surface_new (wayland_display,
                                         __func__,
                                         400, 400, 0xff00ffff);
  g_signal_connect (wayland_surface, "key-event", G_CALLBACK (on_key_event), recorded);
  wl_surface_commit (wayland_surface->wl_surface);

  g_debug ("Binding keyboard capability");
  session_add_seat_capability (session, EI_DEVICE_CAP_KEYBOARD);
  while (!session->keyboard)
    g_main_context_iteration (NULL, TRUE);

  while (wayland_display->keyboard_focus != wayland_surface)
    g_main_context_iteration (NULL, TRUE);

  ei_device_keyboard_key (session->keyboard, KEY_B, true);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (session->keyboard, KEY_B, false);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());

  session_ei_roundtrip (session);
  send_command ("flush_input", NULL);

  old_keyboard = ei_device_ref (session->keyboard);

  send_command ("switch_keyboard_layout", "us", "dvorak-alt-intl", NULL);

  /* Key events to the old keyboard should be dropped. */
  ei_device_keyboard_key (old_keyboard, KEY_B, true);
  ei_device_frame (old_keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (old_keyboard, KEY_B, false);
  ei_device_frame (old_keyboard, g_get_monotonic_time ());

  session_ei_roundtrip (session);
  send_command ("flush_input", NULL);
  g_assert_true (session->keyboard != old_keyboard);

  ei_device_unref (old_keyboard);

  ei_device_keyboard_key (session->keyboard, KEY_B, true);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (session->keyboard, KEY_B, false);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  session_ei_roundtrip (session);
  send_command ("flush_input", NULL);

  wl_display_roundtrip (wayland_display->display);

  g_assert_cmpuint (recorded->len, ==, G_N_ELEMENTS (expected_keys));
  for (i = 0; i < recorded->len; i++)
    {
      KeyRecord key_record = g_array_index (recorded, KeyRecord, i);

      g_assert_cmpuint (key_record.keycode, ==, expected_keys[i].keycode);
      g_assert_cmpuint (key_record.keysym, ==, expected_keys[i].keysym);
      g_assert_cmpint (key_record.pressed, ==, expected_keys[i].pressed);
    }

  g_clear_object (&wayland_surface);
  wl_display_roundtrip (wayland_display->display);
}

static void
change_keyboard_layout_test (void)
{
  g_autoptr (WaylandDisplay) wayland_display = NULL;
  g_autoptr (WaylandSurface) wayland_surface = NULL;
  g_autoptr (GArray) recorded = NULL;
  struct ei_device *old_keyboard;
  KeyRecord expected_keys[] = {
    { .keycode = KEY_B, .keysym = XKB_KEY_b, .pressed = TRUE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_b, .pressed = FALSE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_x, .pressed = TRUE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_x, .pressed = FALSE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_b, .pressed = TRUE, },
    { .keycode = KEY_B, .keysym = XKB_KEY_b, .pressed = FALSE, },
  };
  size_t i;

  g_debug ("Resetting keyboard layout");
  send_command ("switch_keyboard_layout", "us", NULL);
  send_command ("flush_input", NULL);
  send_command ("dispatch", NULL);

  recorded = g_array_new (FALSE, FALSE, sizeof (KeyRecord));
  wayland_display = wayland_display_new (WAYLAND_DISPLAY_CAPABILITY_NONE);
  wayland_surface = wayland_surface_new (wayland_display,
                                         __func__,
                                         400, 400, 0xff00ffff);
  g_signal_connect (wayland_surface, "key-event", G_CALLBACK (on_key_event), recorded);
  wl_surface_commit (wayland_surface->wl_surface);

  g_debug ("Binding keyboard capability");
  session_add_seat_capability (session, EI_DEVICE_CAP_KEYBOARD);
  while (!session->keyboard)
    g_main_context_iteration (NULL, TRUE);
  while (wayland_display->keyboard_focus != wayland_surface)
    g_main_context_iteration (NULL, TRUE);

  ei_device_keyboard_key (session->keyboard, KEY_B, true);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (session->keyboard, KEY_B, false);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());

  /* Work around un-ordered input and modifier events by flushing before
   * sending any more events. */
  send_command ("flush_input", NULL);
  send_command ("dispatch", NULL);

  g_debug ("Changing keyboard layout");
  old_keyboard = ei_device_ref (session->keyboard);
  session_set_keymap (session, "us,us", "dvorak-alt-intl,");
  session_ei_roundtrip (session);
  g_assert_true (session->keyboard != old_keyboard);
  ei_device_unref (old_keyboard);

  /* Work around un-ordered input and modifier events by flushing before
   * sending any more events. */
  send_command ("flush_input", NULL);
  send_command ("dispatch", NULL);

  ei_device_keyboard_key (session->keyboard, KEY_B, true);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (session->keyboard, KEY_B, false);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());

  g_debug ("Changing keyboard layout index");
  old_keyboard = ei_device_ref (session->keyboard);
  session_set_keymap_layout_index (session, 1);
  session_ei_roundtrip (session);
  g_assert_true (session->keyboard == old_keyboard);
  ei_device_unref (old_keyboard);

  /* Work around un-ordered input and modifier events by flushing before
   * sending any more events. */
  send_command ("flush_input", NULL);
  send_command ("dispatch", NULL);

  ei_device_keyboard_key (session->keyboard, KEY_B, true);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());
  ei_device_keyboard_key (session->keyboard, KEY_B, false);
  ei_device_frame (session->keyboard, g_get_monotonic_time ());

  session_ei_roundtrip (session);
  send_command ("flush_input", NULL);
  wl_display_roundtrip (wayland_display->display);

  g_assert_cmpuint (recorded->len, ==, G_N_ELEMENTS (expected_keys));
  for (i = 0; i < recorded->len; i++)
    {
      KeyRecord key_record = g_array_index (recorded, KeyRecord, i);

      g_assert_cmpuint (key_record.keycode, ==, expected_keys[i].keycode);
      g_assert_cmpuint (key_record.keysym, ==, expected_keys[i].keysym);
      g_assert_cmpint (key_record.pressed, ==, expected_keys[i].pressed);
    }
}

static void
change_viewport_test (void)
{
  struct ei_device *old_pointer;

  g_debug ("Binding absolute pointer capability");
  session_add_seat_capability (session,
                               EI_DEVICE_CAP_POINTER_ABSOLUTE);
  while (!session->pointer)
    g_main_context_iteration (NULL, TRUE);

  g_debug ("Move absolute pointer");
  ei_device_pointer_motion_absolute (session->pointer, 1.0, 1.0);
  ei_device_frame (session->pointer, g_get_monotonic_time ());

  session_ei_roundtrip (session);
  send_command ("flush_input", NULL);

  old_pointer = ei_device_ref (session->pointer);

  send_command ("update_viewports", session_get_object_path (session), NULL);

  ei_device_pointer_motion_absolute (old_pointer, 10.0, 10.0);
  ei_device_frame (old_pointer, g_get_monotonic_time ());

  ei_device_unref (old_pointer);
}

static void
clipboard_test (void)
{
  g_autoptr (WaylandDisplay) wayland_display = NULL;
  g_autoptr (WaylandSurface) wayland_surface = NULL;
  gboolean session_owner_changed;
  gboolean wayland_owner_changed;
  const char *wayland_text_plain_value =
    "text/plain data from Wayland";
  const char *wayland_text_plain_utf8_value =
    "text/plain data (UTF-8) from wayland";
  const char *remote_desktop_text_plain_value =
    "text/plain data from remote desktop";
  const char *remote_desktop_text_plain_utf8_value =
    "text/plain data (UTF-8) remote desktopwayland";
  char *value;

  wayland_display = wayland_display_new (WAYLAND_DISPLAY_CAPABILITY_NONE);
  wayland_surface = wayland_surface_new (wayland_display,
                                         __func__,
                                         400, 400, 0xffff00ff);
  wl_surface_commit (wayland_surface->wl_surface);

  session_add_seat_capability (session, EI_DEVICE_CAP_KEYBOARD);
  while (!session->keyboard)
    g_main_context_iteration (NULL, TRUE);

  while (wayland_display->keyboard_focus != wayland_surface)
    g_main_context_iteration (NULL, TRUE);

  session_owner_changed = FALSE;
  g_signal_connect_swapped (session, "selection-owner-changed",
                            G_CALLBACK (set_true_cb), &session_owner_changed);

  wayland_display_set_selection (wayland_display,
                                 "text/plain",
                                 wayland_text_plain_value,
                                 "text/plain;charset=UTF-8",
                                 wayland_text_plain_utf8_value,
                                 NULL);

  while (!session_owner_changed)
    g_main_context_iteration (NULL, TRUE);

  g_assert_cmpuint (g_strv_length (session->mime_types), ==, 2);

  value = session_read_selection (session, "text/plain");
  g_assert_cmpstr (value, ==, wayland_text_plain_value);
  g_free (value);

  value = session_read_selection (session, "text/plain;charset=UTF-8");
  g_assert_cmpstr (value, ==, wayland_text_plain_utf8_value);
  g_free (value);

  wayland_owner_changed = FALSE;
  g_signal_connect_swapped (wayland_display, "selection-owner-changed",
                            G_CALLBACK (set_true_cb), &wayland_owner_changed);

  session_set_selection (session,
                         "text/plain",
                         remote_desktop_text_plain_value,
                         "text/plain;charset=UTF-8",
                         remote_desktop_text_plain_utf8_value,
                         NULL);

  while (!wayland_owner_changed)
    g_main_context_iteration (NULL, TRUE);

  value = wayland_display_read_selection (wayland_display, "text/plain");
  g_assert_cmpstr (value, ==, remote_desktop_text_plain_value);
  g_free (value);
  value = wayland_display_read_selection (wayland_display, "text/plain;charset=UTF-8");
  g_assert_cmpstr (value, ==, remote_desktop_text_plain_utf8_value);
  g_free (value);
}

static void
clipboard_close_test (void)
{
  g_autoptr (WaylandDisplay) wayland_display = NULL;
  g_autoptr (WaylandSurface) wayland_surface = NULL;
  gboolean session_owner_changed;
  const char *wayland_text_plain_value = "sample data";
  char *value;

  wayland_display = wayland_display_new (WAYLAND_DISPLAY_CAPABILITY_NONE);
  wayland_surface = wayland_surface_new (wayland_display,
                                         __func__,
                                         400, 400, 0xffff00ff);
  wl_surface_commit (wayland_surface->wl_surface);

  session_add_seat_capability (session, EI_DEVICE_CAP_KEYBOARD);
  while (!session->keyboard)
    g_main_context_iteration (NULL, TRUE);

  while (wayland_display->keyboard_focus != wayland_surface)
    g_main_context_iteration (NULL, TRUE);

  session_owner_changed = FALSE;
  g_signal_connect_swapped (session, "selection-owner-changed",
                            G_CALLBACK (set_true_cb), &session_owner_changed);

  wayland_display_set_selection (wayland_display,
                                 "text/plain",
                                 wayland_text_plain_value,
                                 NULL);

  while (!session_owner_changed)
    g_main_context_iteration (NULL, TRUE);

  session_set_selection_read_closes (session, TRUE);

  value = session_read_selection (session, "text/plain");
  g_assert_null (value);

  session_set_selection_read_closes (session, FALSE);

  value = session_read_selection (session, "text/plain");
  g_assert_cmpstr (value, ==, wayland_text_plain_value);
  g_free (value);
}

static void
run_test (int         argc,
          const char *test_case)
{
  g_debug ("Running test %s", test_case);

  if (strcmp (test_case, "emit-after-unbind") == 0)
    emit_after_unbind_test ();
  else if (strcmp (test_case, "keyboard-layout-changed") == 0)
    keyboard_layout_changed_test ();
  else if (strcmp (test_case, "change-keyboard-layout") == 0)
    change_keyboard_layout_test ();
  else if (strcmp (test_case, "change-viewport") == 0)
    change_viewport_test ();
  else if (strcmp (test_case, "clipboard") == 0)
    clipboard_test ();
  else if (strcmp (test_case, "clipboard-close") == 0)
    clipboard_close_test ();
  else
    g_error ("Unknown test '%s'", test_case);
}

static void
print_to_stderr (const char *text)
{
  fputs (text, stderr);
  fflush (stderr);
}

int
main (int    argc,
      char **argv)
{
  GInputStream *stdin_unix_stream;
  Monitor *monitor;

  g_set_print_handler (print_to_stderr);
  g_test_init (&argc, &argv, NULL);
  g_assert_cmpint (argc, ==, 3);

  stdin_unix_stream = g_unix_input_stream_new (fileno (stdin), FALSE);
  stdin_stream = g_data_input_stream_new (stdin_unix_stream);
  g_object_unref (stdin_unix_stream);

  g_debug ("Initializing PipeWire");
  init_pipewire ();

  if (g_strcmp0 (argv[1], "remote-desktop") == 0)
    test_mode = TEST_MODE_REMOTE_DESKTOP;
  else if (g_strcmp0 (argv[1], "remote-platform") == 0)
    test_mode = TEST_MODE_REMOTE_PLATFORM;
  else
    g_assert_not_reached ();

  switch (test_mode)
    {
    case TEST_MODE_REMOTE_DESKTOP:
      g_debug ("Creating remote desktop session");
      remote_desktop = remote_desktop_new (REMOTE_DESKTOP_TYPE_PRIVATE);
      screen_cast = screen_cast_new ();
      session = screen_cast_create_session (remote_desktop, screen_cast);
      session_connect_to_eis (session);
      stream = session_record_virtual (session, 800, 600,
                                       CURSOR_MODE_METADATA);

      g_debug ("Starting remote desktop session");
      session_start (session);
      break;
    case TEST_MODE_REMOTE_PLATFORM:
      g_debug ("Creating remote platform session");
      remote_desktop = remote_desktop_new (REMOTE_DESKTOP_TYPE_FDO);
      session = remote_desktop_create_session (remote_desktop);
      session_connect_to_eis (session);
      monitor = session_create_virtual_monitor (session);
      stream = monitor_record_stream (monitor, 800, 600, CURSOR_MODE_METADATA);
      break;
    }

  run_test (argc, argv[2]);

  switch (test_mode)
    {
    case TEST_MODE_REMOTE_DESKTOP:
      g_debug ("Stopping session");
      session_stop (session);

      stream_free (stream);
      g_object_unref (session);
      screen_cast_free (screen_cast);
      remote_desktop_free (remote_desktop);
      break;
    case TEST_MODE_REMOTE_PLATFORM:
      monitor_remove (monitor);
      session_stop (session);
      g_object_unref (session);
      remote_desktop_free (remote_desktop);
      break;
    }

  release_pipewire ();

  g_object_unref (stdin_stream);

  g_debug ("Done");

  return EXIT_SUCCESS;
}
