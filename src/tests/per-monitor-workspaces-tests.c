/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */

/*
 * Copyright (C) 2026 Mutter Contributors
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
 */

#include "config.h"

#include <glib.h>

#include "meta/prefs.h"

/**
 * Test: Preference getter returns correct default
 *
 * Verifies meta_prefs_get_per_monitor_workspaces() exists and returns
 * the correct default value (false for backward compatibility).
 */
static void
meta_test_per_monitor_workspaces_preference_getter (void)
{
  gboolean enabled;

  enabled = meta_prefs_get_per_monitor_workspaces ();

  g_assert_false (enabled);
}

/**
 * Test: Preference getter is idempotent
 *
 * Ensures successive calls return the same value.
 */
static void
meta_test_per_monitor_workspaces_preference_idempotent (void)
{
  gboolean first_call, second_call;

  first_call = meta_prefs_get_per_monitor_workspaces ();
  second_call = meta_prefs_get_per_monitor_workspaces ();

  g_assert_cmpint (first_call, ==, second_call);
}

/**
 * Test: Preference returns valid boolean
 *
 * Validates the function returns a proper boolean value.
 */
static void
meta_test_per_monitor_workspaces_preference_is_boolean (void)
{
  gboolean value;

  value = meta_prefs_get_per_monitor_workspaces ();

  g_assert_true (value == TRUE || value == FALSE);
}

/**
 * Test: META_PREF_PER_MONITOR_WORKSPACES enum exists
 *
 * Confirms the preference enum value is defined.
 */
static void
meta_test_per_monitor_workspaces_preference_enum_exists (void)
{
  MetaPreference pref;

  pref = META_PREF_PER_MONITOR_WORKSPACES;

  g_assert_cmpint (pref, >=, 0);
}

static void
init_tests (void)
{
  g_test_add_func ("/per-monitor-workspaces/preference-getter",
                   meta_test_per_monitor_workspaces_preference_getter);
  g_test_add_func ("/per-monitor-workspaces/preference-idempotent",
                   meta_test_per_monitor_workspaces_preference_idempotent);
  g_test_add_func ("/per-monitor-workspaces/preference-is-boolean",
                   meta_test_per_monitor_workspaces_preference_is_boolean);
  g_test_add_func ("/per-monitor-workspaces/preference-enum-exists",
                   meta_test_per_monitor_workspaces_preference_enum_exists);
}

int
main (int    argc,
      char **argv)
{
  g_test_init (&argc, &argv, NULL);

  init_tests ();

  return g_test_run ();
}
