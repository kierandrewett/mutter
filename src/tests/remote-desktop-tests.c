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

#include "backends/meta-backend-private.h"
#include "backends/meta-dbus-session-manager.h"
#include "backends/meta-remote-desktop-session.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-test/meta-context-test.h"

static MetaContext *test_context;

static void
meta_test_remote_desktop_emit_after_unbind (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_NONE,
                                            "mutter-remote-desktop-tests-client",
                                            "emit-after-unbind",
                                            NULL);
  meta_wait_test_process (subprocess);
}

static void
set_keymap_cb (GObject      *source_object,
               GAsyncResult *result,
               gpointer      user_data)
{
  MetaBackend *backend = META_BACKEND (source_object);
  gboolean *done = user_data;
  g_autoptr (GError) error = NULL;

  g_assert_true (meta_backend_set_keymap_finish (backend, result, &error));
  g_assert_no_error (error);

  *done = TRUE;
}

static gboolean
remote_desktop_test_client_command (int      argc,
                                    GStrv    argv,
                                    gpointer user_data)
{
  if (argc == 1 && strcmp (argv[0], "flush_input") == 0)
    {
      g_debug ("Flushing input");
      meta_flush_input (test_context);
      return TRUE;
    }
  else if (argc == 3 && strcmp (argv[0], "switch_keyboard_layout") == 0)
    {
      MetaBackend *backend = meta_context_get_backend (test_context);
      const char *layout = argv[1];
      const char *variant = argv[2];
      g_autoptr (MetaKeymapDescription) keymap_description = NULL;
      gboolean done = FALSE;

      g_debug ("Switching keyboard layout to %s, %s", layout, variant);
      keymap_description = meta_keymap_description_new_from_rules (NULL,
                                                                   layout,
                                                                   variant,
                                                                   NULL,
                                                                   NULL,
                                                                   NULL);
      meta_backend_set_keymap_async (backend, keymap_description, 0,
                                     NULL, set_keymap_cb, &done);
      while (!done)
        g_main_context_iteration (NULL, TRUE);

      return TRUE;
    }
  else if (argc == 2 && strcmp (argv[0], "update_viewports") == 0)
    {
      MetaBackend *backend = meta_context_get_backend (test_context);
      MetaRemoteDesktop *remote_desktop =
        meta_backend_get_remote_desktop (backend);
      MetaDbusSessionManager *session_manager =
        META_DBUS_SESSION_MANAGER (remote_desktop);
      MetaDbusSession *dbus_session;
      MetaRemoteDesktopSession *session;
      MetaEis *eis;

      dbus_session =
        meta_dbus_session_manager_get_session (session_manager,
                                               argv[1]);
      session =
        META_REMOTE_DESKTOP_SESSION (dbus_session);
      eis = meta_remote_desktop_session_get_eis (session);

      g_signal_emit_by_name (eis, "viewports-changed");

      return TRUE;
    }
  else
    {
      return FALSE;
    }
}

static void
meta_test_remote_desktop_keyboard_layout (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            "keyboard-layout",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);
}

typedef struct
{
  ClutterEventType type;
  ClutterTouchpadGesturePhase phase;
  uint32_t n_fingers;
  double dx;
  double dy;
  double scale;
  double angle_delta;
} GestureEventLog;

static gboolean
gesture_event_filter_cb (const ClutterEvent *event,
                         ClutterActor       *event_actor,
                         gpointer            user_data)
{
  GArray *gesture_events = user_data;
  ClutterEventType type = clutter_event_type (event);

  if (type == CLUTTER_TOUCHPAD_SWIPE ||
      type == CLUTTER_TOUCHPAD_PINCH ||
      type == CLUTTER_TOUCHPAD_HOLD)
    {
      GestureEventLog entry = { 0 };
      double dx = 0, dy = 0;

      entry.type = type;
      entry.phase = clutter_event_get_gesture_phase (event);
      entry.n_fingers =
        clutter_event_get_touchpad_gesture_finger_count (event);
      clutter_event_get_gesture_motion_delta (event, &dx, &dy);
      entry.dx = dx;
      entry.dy = dy;

      if (type == CLUTTER_TOUCHPAD_PINCH)
        {
          entry.scale = clutter_event_get_gesture_pinch_scale (event);
          entry.angle_delta =
            clutter_event_get_gesture_pinch_angle_delta (event);
        }

      g_array_append_val (gesture_events, entry);
    }

  return CLUTTER_EVENT_PROPAGATE;
}

static void
assert_gesture_event (GArray                      *events,
                      int                          index,
                      ClutterEventType             expected_type,
                      ClutterTouchpadGesturePhase  expected_phase,
                      uint32_t                     expected_n_fingers,
                      double                       expected_dx,
                      double                       expected_dy,
                      double                       expected_scale,
                      double                       expected_angle_delta)
{
  const GestureEventLog *entry;

  g_assert_cmpint (index, <, (int) events->len);

  entry = &g_array_index (events, GestureEventLog, index);
  g_assert_cmpint (entry->type, ==, expected_type);
  g_assert_cmpint (entry->phase, ==, expected_phase);
  g_assert_cmpuint (entry->n_fingers, ==, expected_n_fingers);
  g_assert_cmpfloat_with_epsilon (entry->dx, expected_dx, DBL_EPSILON);
  g_assert_cmpfloat_with_epsilon (entry->dy, expected_dy, DBL_EPSILON);

  if (expected_type == CLUTTER_TOUCHPAD_PINCH)
    {
      g_assert_cmpfloat_with_epsilon (entry->scale, expected_scale, DBL_EPSILON);
      g_assert_cmpfloat_with_epsilon (entry->angle_delta, expected_angle_delta,
                                      DBL_EPSILON);
    }
}

static void
meta_test_remote_desktop_gestures (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;
  g_autoptr (GArray) gesture_events = NULL;
  guint filter_id;
  int i;

  gesture_events = g_array_new (FALSE, TRUE, sizeof (GestureEventLog));

  filter_id = clutter_event_add_filter (NULL,
                                        gesture_event_filter_cb,
                                        NULL,
                                        gesture_events);

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            "gestures",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);

  clutter_event_remove_filter (filter_id);

  i = 0;

  /* Swipe gesture: begin, update, end (3 fingers) */
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_SWIPE,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN,
                        3, 0.0, 0.0, 0.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_SWIPE,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_UPDATE,
                        3, 10.0, 20.0, 0.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_SWIPE,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_END,
                        3, 0.0, 0.0, 0.0, 0.0);

  /* Pinch gesture: begin, update, end (2 fingers) */
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_PINCH,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN,
                        2, 0.0, 0.0, 1.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_PINCH,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_UPDATE,
                        2, 5.0, 5.0, 1.5, 45.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_PINCH,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_END,
                        2, 0.0, 0.0, 1.0, 0.0);

  /* Hold gesture: begin, end (4 fingers) */
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_HOLD,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN,
                        4, 0.0, 0.0, 0.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_HOLD,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_END,
                        4, 0.0, 0.0, 0.0, 0.0);

  /* Cancelled swipe gesture (3 fingers) */
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_SWIPE,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN,
                        3, 0.0, 0.0, 0.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_SWIPE,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_UPDATE,
                        3, 1.0, 2.0, 0.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_SWIPE,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_CANCEL,
                        3, 0.0, 0.0, 0.0, 0.0);

  /* Cancelled pinch gesture (2 fingers) */
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_PINCH,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN,
                        2, 0.0, 0.0, 1.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_PINCH,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_CANCEL,
                        2, 0.0, 0.0, 1.0, 0.0);

  /* Cancelled hold gesture (3 fingers) */
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_HOLD,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN,
                        3, 0.0, 0.0, 0.0, 0.0);
  assert_gesture_event (gesture_events, i++,
                        CLUTTER_TOUCHPAD_HOLD,
                        CLUTTER_TOUCHPAD_GESTURE_PHASE_CANCEL,
                        3, 0.0, 0.0, 0.0, 0.0);

  g_assert_cmpint (gesture_events->len, ==, i);
}

static void
meta_test_remote_desktop_change_viewport (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaRemoteDesktop *remote_desktop = meta_backend_get_remote_desktop (backend);
  MetaDbusSessionManager *session_manager =
    META_DBUS_SESSION_MANAGER (remote_desktop);
  ClutterSeat *seat = meta_backend_get_default_seat (backend);
  g_autoptr (GSubprocess) subprocess = NULL;
  graphene_point_t pos;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            "change-viewport",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);

  while (meta_dbus_session_manager_get_num_sessions (session_manager) > 0)
    g_main_context_iteration (NULL, TRUE);

  meta_flush_input (test_context);

  clutter_seat_query_state (seat, NULL, &pos, NULL);

  g_assert_cmpfloat_with_epsilon (pos.x, 1.0f, DBL_EPSILON);
  g_assert_cmpfloat_with_epsilon (pos.y, 1.0f, DBL_EPSILON);
}

static void
init_tests (void)
{
  g_test_add_func ("/backends/native/remote-desktop/emit-after-unbind",
                   meta_test_remote_desktop_emit_after_unbind);
  g_test_add_func ("/backends/native/remote-desktop/keyboard-layout",
                   meta_test_remote_desktop_keyboard_layout);
  g_test_add_func ("/backends/native/remote-desktop/gestures",
                   meta_test_remote_desktop_gestures);
  g_test_add_func ("/backends/native/remote-desktop/change-viewport",
                   meta_test_remote_desktop_change_viewport);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (MetaContext) context = NULL;

  context = meta_create_test_context (META_CONTEXT_TEST_TYPE_HEADLESS,
                                      META_CONTEXT_TEST_FLAG_NO_X11);
  g_assert_true (meta_context_configure (context, &argc, &argv, NULL));

  test_context = context;

  init_tests ();

  return meta_context_test_run_tests (META_CONTEXT_TEST (context),
                                      META_TEST_RUN_FLAG_NONE);
}
