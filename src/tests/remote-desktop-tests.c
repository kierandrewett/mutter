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
#include "backends/meta-remote-platform-session.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-test/meta-context-test.h"

typedef enum
{
  TEST_MODE_REMOTE_DESKTOP,
  TEST_MODE_REMOTE_PLATFORM,
} TestMode;

static MetaContext *test_context;
static MetaDbusSessionManager *session_manager;
static TestMode test_mode;

static const char *
get_test_mode_string (void)
{
  switch (test_mode)
    {
    case TEST_MODE_REMOTE_DESKTOP:
      return "remote-desktop";
    case TEST_MODE_REMOTE_PLATFORM:
      return "remote-platform";
    }
  g_assert_not_reached ();
}

static void
meta_test_remote_desktop_emit_after_unbind (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_NONE,
                                            "mutter-remote-desktop-tests-client",
                                            get_test_mode_string (),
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

static MetaEis *
eis_from_session (const char *session_path)
{
  MetaDbusSession *dbus_session =
    meta_dbus_session_manager_get_session (session_manager, session_path);

  switch (test_mode)
    {
    case TEST_MODE_REMOTE_DESKTOP:
      {
        MetaRemoteDesktopSession *session =
          META_REMOTE_DESKTOP_SESSION (dbus_session);

        return meta_remote_desktop_session_get_eis (session);
      }
    case TEST_MODE_REMOTE_PLATFORM:
      {
        MetaRemotePlatformSession *session =
          META_REMOTE_PLATFORM_SESSION (dbus_session);

        return meta_remote_platform_session_get_eis (session);
      }
    }

  g_assert_not_reached ();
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
  else if (argc == 1 && strcmp (argv[0], "dispatch") == 0)
    {
      g_debug ("Flushing input");
      while (TRUE)
        {
          if (!g_main_context_iteration (NULL, FALSE))
            break;
        }
      return TRUE;
    }
  else if ((argc == 3 || argc == 2) && strcmp (argv[0], "switch_keyboard_layout") == 0)
    {
      MetaBackend *backend = meta_context_get_backend (test_context);
      const char *layout = argv[1];
      const char *variant = argc == 3 ? argv[2] : "";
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
      MetaEis *eis = eis_from_session (argv[1]);

      g_signal_emit_by_name (eis, "viewports-changed");

      return TRUE;
    }
  else
    {
      return FALSE;
    }
}

static void
meta_test_remote_desktop_keyboard_layout_changed (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            get_test_mode_string (),
                                            "keyboard-layout-changed",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);
}

static void
meta_test_remote_desktop_change_keyboard_layout (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            get_test_mode_string (),
                                            "change-keyboard-layout",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);
}

static void
meta_test_remote_desktop_change_viewport (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterSeat *seat = meta_backend_get_default_seat (backend);
  g_autoptr (GSubprocess) subprocess = NULL;
  graphene_point_t pos;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            get_test_mode_string (),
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
meta_test_remote_desktop_clipboard (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            get_test_mode_string (),
                                            "clipboard",
                                            NULL);
  meta_wait_test_process (subprocess);
}

static void
meta_test_remote_desktop_clipboard_close (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  g_test_expect_message ("libmutter", G_LOG_LEVEL_MESSAGE,
                         "Added virtual monitor *");
  g_test_expect_message ("libmutter", G_LOG_LEVEL_WARNING,
                         "Could not fetch selection data for remote desktop "
                         "session: Error writing to file descriptor: "
                         "Broken pipe");

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            get_test_mode_string (),
                                            "clipboard-close",
                                            NULL);
  meta_wait_test_process (subprocess);

  g_test_assert_expected_messages ();
}

static void
init_tests (void)
{
  g_test_add_func ("/backends/native/remote-desktop/emit-after-unbind",
                   meta_test_remote_desktop_emit_after_unbind);
  g_test_add_func ("/backends/native/remote-desktop/keyboard-layout-changed",
                   meta_test_remote_desktop_keyboard_layout_changed);
  g_test_add_func ("/backends/native/remote-desktop/change-keyboard-layout",
                   meta_test_remote_desktop_change_keyboard_layout);
  g_test_add_func ("/backends/native/remote-desktop/change-viewport",
                   meta_test_remote_desktop_change_viewport);
  g_test_add_func ("/backends/native/remote-desktop/clipboard",
                   meta_test_remote_desktop_clipboard);
  g_test_add_func ("/backends/native/remote-desktop/clipboard-close",
                   meta_test_remote_desktop_clipboard_close);
}

static void
on_before_tests (MetaContext *context,
                 const char  *test_mode_string)
{
  MetaBackend *backend = meta_context_get_backend (context);

  if (g_strcmp0 (test_mode_string, "remote-desktop") == 0)
    {
      session_manager =
        META_DBUS_SESSION_MANAGER (meta_backend_get_remote_desktop (backend));
      test_mode = TEST_MODE_REMOTE_DESKTOP;
    }
  else if (g_strcmp0 (test_mode_string, "remote-platform") == 0)
    {
      session_manager =
        META_DBUS_SESSION_MANAGER (meta_backend_get_remote_platform (backend));
      test_mode = TEST_MODE_REMOTE_PLATFORM;
    }
  else
    {
      g_assert_not_reached ();
    }
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (MetaContext) context = NULL;
  g_autofree char *test_mode_string = NULL;
  GOptionEntry options[] = {
    {
      "mode", 0, 0, G_OPTION_ARG_STRING,
      &test_mode_string,
      "Run tests with either private API or fdo API",
      "MODE"
    },
    { NULL }
  };

  context = meta_create_test_context (META_CONTEXT_TEST_TYPE_HEADLESS,
                                      META_CONTEXT_TEST_FLAG_NO_X11);
  meta_context_add_option_entries (context, options, GETTEXT_PACKAGE);
  g_assert_true (meta_context_configure (context, &argc, &argv, NULL));

  test_context = context;

  g_signal_connect (context, "before-tests",
                    G_CALLBACK (on_before_tests), test_mode_string);

  init_tests ();

  return meta_context_test_run_tests (META_CONTEXT_TEST (context),
                                      META_TEST_RUN_FLAG_NONE);
}
