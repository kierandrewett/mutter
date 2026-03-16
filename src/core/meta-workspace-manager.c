/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */

/*
 * Copyright (C) 2001 Havoc Pennington
 * Copyright (C) 2002, 2003, 2004 Red Hat, Inc.
 * Copyright (C) 2003, 2004 Rob Adams
 * Copyright (C) 2004-2006 Elijah Newren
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

#include "core/meta-workspace-manager-private.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backends/meta-backend-private.h"
#include "backends/meta-monitor-manager-private.h"
#include "core/display-private.h"
#include "core/window-private.h"
#include "core/workspace-private.h"
#include "meta/meta-enum-types.h"
#include "meta/prefs.h"
#include "meta/util.h"

G_DEFINE_TYPE (MetaWorkspaceManager, meta_workspace_manager, G_TYPE_OBJECT)

/* Forward declarations */
static void meta_workspace_manager_setup_per_monitor_workspaces (MetaWorkspaceManager *workspace_manager);
static void on_monitors_changed (MetaMonitorManager   *monitor_manager,
                                 MetaWorkspaceManager *workspace_manager);

enum
{
  WORKSPACE_ADDED,
  WORKSPACE_REMOVED,
  WORKSPACE_SWITCHED,
  WORKSPACES_REORDERED,
  ACTIVE_WORKSPACE_CHANGED,
  SHOWING_DESKTOP_CHANGED,
  LAST_SIGNAL
};

enum
{
  PROP_0,

  PROP_LAYOUT_COLUMNS,
  PROP_LAYOUT_ROWS,

  PROP_N_WORKSPACES,
  PROP_PER_MONITOR_WORKSPACES
};

static guint workspace_manager_signals [LAST_SIGNAL] = { 0 };

static void prefs_changed_callback (MetaPreference pref,
                                    gpointer       data);

static void meta_workspace_manager_init_workspaces (MetaWorkspaceManager *workspace_manager);

static void
free_monitor_workspace_state (gpointer data)
{
  MetaMonitorWorkspaceState *state = data;

  if (state)
    {
      g_list_free (state->workspaces);
      g_free (state);
    }
}

static gboolean
is_per_monitor_mode (MetaWorkspaceManager *workspace_manager)
{
  return workspace_manager->per_monitor_workspaces;
}

/**
 * meta_workspace_manager_remove_from_monitor_state:
 * @workspace_manager: a #MetaWorkspaceManager
 * @workspace: the workspace to remove from per-monitor state
 *
 * Removes a workspace from its associated monitor's workspace list.
 * Called automatically by meta_workspace_remove() to avoid orphaned references.
 * Updates monitor_index for remaining workspaces and handles active workspace
 * removal.
 */
void
meta_workspace_manager_remove_from_monitor_state (MetaWorkspaceManager *workspace_manager,
                                                  MetaWorkspace        *workspace)
{
  MetaLogicalMonitor *monitor;
  MetaMonitorWorkspaceState *state;
  GList *l;
  int idx;

  if (!workspace_manager->monitor_workspace_states)
    return;

  monitor = workspace->visible_on_monitor;
  if (!monitor)
    {
      /* Workspace not associated with a monitor - search all states */
      GHashTableIter iter;
      gpointer key, value;

      g_hash_table_iter_init (&iter, workspace_manager->monitor_workspace_states);
      while (g_hash_table_iter_next (&iter, &key, &value))
        {
          state = value;
          if (g_list_find (state->workspaces, workspace))
            {
              monitor = key;
              break;
            }
        }
    }

  if (!monitor)
    return;

  state = g_hash_table_lookup (workspace_manager->monitor_workspace_states, monitor);
  if (!state)
    return;

  meta_topic (META_DEBUG_WORKSPACES,
              "Removing workspace (monitor_index=%d, global_index=%d) from monitor state",
              workspace->monitor_index, meta_workspace_index (workspace));

  state->workspaces = g_list_remove (state->workspaces, workspace);

  /* Renumber remaining workspaces on this monitor */
  for (l = state->workspaces, idx = 0; l; l = l->next, idx++)
    ((MetaWorkspace *)l->data)->monitor_index = idx;

  /* Handle if we removed the active workspace on this monitor */
  if (state->active_workspace == workspace)
    {
      if (state->workspaces)
        state->active_workspace = state->workspaces->data;
      else
        state->active_workspace = NULL;

      meta_topic (META_DEBUG_WORKSPACES,
                  "Active workspace on monitor removed, new active: %p",
                  state->active_workspace);
    }
}

static void
meta_workspace_manager_get_property (GObject    *object,
                                     guint       prop_id,
                                     GValue     *value,
                                     GParamSpec *pspec)
{
  MetaWorkspaceManager *workspace_manager = META_WORKSPACE_MANAGER (object);

  switch (prop_id)
    {
    case PROP_LAYOUT_COLUMNS:
      g_value_set_int (value, meta_workspace_manager_get_layout_columns (workspace_manager));
      break;
    case PROP_LAYOUT_ROWS:
      g_value_set_int (value, meta_workspace_manager_get_layout_rows (workspace_manager));
      break;
    case PROP_N_WORKSPACES:
      g_value_set_int (value, meta_workspace_manager_get_n_workspaces (workspace_manager));
      break;
    case PROP_PER_MONITOR_WORKSPACES:
      g_value_set_boolean (value, workspace_manager->per_monitor_workspaces);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
meta_workspace_manager_finalize (GObject *object)
{
  MetaWorkspaceManager *workspace_manager = META_WORKSPACE_MANAGER (object);

  meta_prefs_remove_listener (prefs_changed_callback, workspace_manager);

  workspace_manager->active_workspace = NULL;
  while (workspace_manager->workspaces)
    meta_workspace_remove (workspace_manager->workspaces->data);

  /* Cleanup per-monitor workspace states */
  if (workspace_manager->monitor_workspace_states)
    g_hash_table_destroy (workspace_manager->monitor_workspace_states);

  G_OBJECT_CLASS (meta_workspace_manager_parent_class)->finalize (object);
}

static void
meta_workspace_manager_class_init (MetaWorkspaceManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = meta_workspace_manager_get_property;

  object_class->finalize = meta_workspace_manager_finalize;

  workspace_manager_signals[WORKSPACE_ADDED] =
    g_signal_new ("workspace-added",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE,
                  1,
                  G_TYPE_INT);

  workspace_manager_signals[WORKSPACE_REMOVED] =
    g_signal_new ("workspace-removed",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE,
                  1,
                  G_TYPE_INT);

  workspace_manager_signals[WORKSPACE_SWITCHED] =
    g_signal_new ("workspace-switched",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE,
                  3,
                  G_TYPE_INT,
                  G_TYPE_INT,
                  META_TYPE_MOTION_DIRECTION);

  /* Emitted when calling meta_workspace_manager_reorder_workspace.
   *
   * This signal is emitted when a workspace has been reordered to
   * a different index. Note that other workspaces can change
   * their index too when reordering happens.
   */
  workspace_manager_signals[WORKSPACES_REORDERED] =
    g_signal_new ("workspaces-reordered",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0,
                  NULL, NULL, NULL,
                  G_TYPE_NONE, 0);

  workspace_manager_signals[ACTIVE_WORKSPACE_CHANGED] =
    g_signal_new ("active-workspace-changed",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);

  workspace_manager_signals[SHOWING_DESKTOP_CHANGED] =
    g_signal_new ("showing-desktop-changed",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);

  g_object_class_install_property (object_class,
                                   PROP_LAYOUT_COLUMNS,
                                   g_param_spec_int ("layout-columns", NULL, NULL,
                                                     -1, G_MAXINT, 1,
                                                     G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (object_class,
                                   PROP_LAYOUT_ROWS,
                                   g_param_spec_int ("layout-rows", NULL, NULL,
                                                     -1, G_MAXINT, -1,
                                                     G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (object_class,
                                   PROP_N_WORKSPACES,
                                   g_param_spec_int ("n-workspaces", NULL, NULL,
                                                     1, G_MAXINT, 1,
                                                     G_PARAM_READABLE));

  g_object_class_install_property (object_class,
                                   PROP_PER_MONITOR_WORKSPACES,
                                   g_param_spec_boolean ("per-monitor-workspaces",
                                                         "Per-monitor workspaces",
                                                         "Whether each monitor has its own independent workspaces",
                                                         FALSE,
                                                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
}

static void
meta_workspace_manager_init (MetaWorkspaceManager *workspace_manager)
{
}

void
meta_workspace_manager_reload_work_areas (MetaWorkspaceManager *workspace_manager)
{
  GList *l;

  for (l = workspace_manager->workspaces; l; l = l->next)
    {
      MetaWorkspace *workspace = l->data;

      meta_workspace_invalidate_work_area (workspace);
    }
}

MetaWorkspaceManager *
meta_workspace_manager_new (MetaDisplay *display)
{
  MetaWorkspaceManager *workspace_manager;

  workspace_manager = g_object_new (META_TYPE_WORKSPACE_MANAGER, NULL);

  workspace_manager->display = display;
  workspace_manager->active_workspace = NULL;
  workspace_manager->workspaces = NULL;
  workspace_manager->rows_of_workspaces = 1;
  workspace_manager->columns_of_workspaces = -1;
  workspace_manager->vertical_workspaces = FALSE;
  workspace_manager->starting_corner = META_DISPLAY_TOPLEFT;

  /* Initialize per-monitor workspaces support */
  workspace_manager->per_monitor_workspaces = meta_prefs_get_per_monitor_workspaces ();
  workspace_manager->monitor_workspace_states = NULL;

  if (workspace_manager->per_monitor_workspaces)
    {
      MetaContext *context = meta_display_get_context (display);
      MetaBackend *backend = meta_context_get_backend (context);
      MetaMonitorManager *monitor_manager = meta_backend_get_monitor_manager (backend);

      workspace_manager->monitor_workspace_states =
        g_hash_table_new_full (g_direct_hash,
                               g_direct_equal,
                               NULL,
                               free_monitor_workspace_state);

      /* Connect to monitors-changed signal to setup workspaces when monitors are configured */
      g_signal_connect (monitor_manager, "monitors-changed",
                        G_CALLBACK (on_monitors_changed),
                        workspace_manager);
    }

  /* This is the default layout extracted from default
   * variable values in update_num_workspaces ()
   * This can be overridden using _NET_DESKTOP_LAYOUT in
   * meta_x11_display_new (), if it's specified */
  meta_workspace_manager_update_workspace_layout (workspace_manager,
                                                  META_DISPLAY_TOPLEFT,
                                                  FALSE,
                                                  1,
                                                  -1);

  /* There must be at least one workspace at all times,
   * so create that required workspace.
   */
  meta_workspace_new (workspace_manager);

  meta_workspace_manager_init_workspaces (workspace_manager);

  meta_prefs_add_listener (prefs_changed_callback, workspace_manager);

  return workspace_manager;
}

void
meta_workspace_manager_init_workspaces (MetaWorkspaceManager *workspace_manager)
{
  int num;

  g_return_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager));

  /* If per-monitor workspaces is enabled and monitors are ready, set them up now */
  if (workspace_manager->per_monitor_workspaces)
    {
      MetaContext *context = meta_display_get_context (workspace_manager->display);
      MetaBackend *backend = meta_context_get_backend (context);
      MetaMonitorManager *monitor_manager = meta_backend_get_monitor_manager (backend);
      GList *logical_monitors = meta_monitor_manager_get_logical_monitors (monitor_manager);

      if (logical_monitors)
        meta_workspace_manager_setup_per_monitor_workspaces (workspace_manager);
    }
  else
    {
      if (meta_prefs_get_dynamic_workspaces ())
        /* This will be properly updated using _NET_NUMBER_OF_DESKTOPS
         * (if set) in meta_x11_display_new () */
        num = 1;
      else
        num = meta_prefs_get_num_workspaces ();

      meta_workspace_manager_update_num_workspaces (workspace_manager, META_CURRENT_TIME, num);
      meta_workspace_activate (workspace_manager->workspaces->data, META_CURRENT_TIME);
    }

  meta_workspace_manager_reload_work_areas (workspace_manager);
}

/**
 * meta_workspace_manager_setup_per_monitor_workspaces:
 * @workspace_manager: a #MetaWorkspaceManager
 *
 * Initialize per-monitor workspaces. Creates initial workspaces for each
 * monitor when per-monitor-workspaces mode is enabled. Should be called
 * after monitors are configured.
 */
void
meta_workspace_manager_setup_per_monitor_workspaces (MetaWorkspaceManager *workspace_manager)
{
  MetaBackend *backend;
  MetaMonitorManager *monitor_manager;
  GList *logical_monitors, *l;
  int num_workspaces;

  g_return_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager));

  if (!workspace_manager->per_monitor_workspaces)
    return; /* Not in per-monitor mode */

  MetaContext *context = meta_display_get_context (workspace_manager->display);
  backend = meta_context_get_backend (context);
  monitor_manager = meta_backend_get_monitor_manager (backend);
  logical_monitors = meta_monitor_manager_get_logical_monitors (monitor_manager);

  if (!logical_monitors)
    return; /* No monitors yet */

  meta_topic (META_DEBUG_WORKSPACES,
              "Setting up per-monitor workspaces for %d monitors",
              g_list_length (logical_monitors));

  /* Determine number of workspaces per monitor */
  if (meta_prefs_get_dynamic_workspaces ())
    num_workspaces = 1;
  else
    num_workspaces = meta_prefs_get_num_workspaces ();

  /* Clear any existing global workspaces created during init */
  while (workspace_manager->workspaces)
    {
      MetaWorkspace *ws = workspace_manager->workspaces->data;
      workspace_manager->workspaces = g_list_remove (workspace_manager->workspaces, ws);
      g_object_unref (ws);
    }

  /* Create workspaces for each monitor */
  for (l = logical_monitors; l; l = l->next)
    {
      MetaLogicalMonitor *monitor = l->data;
      MetaMonitorWorkspaceState *state;
      int monitor_number;
      int i;

      monitor_number = meta_logical_monitor_get_number (monitor);

      meta_topic (META_DEBUG_WORKSPACES,
                  "Creating workspaces for monitor %d (pointer=%p)",
                  monitor_number, monitor);

      state = g_new0 (MetaMonitorWorkspaceState, 1);
      state->workspaces = NULL;
      state->active_workspace = NULL;

      /* Use monitor pointer as hash key to match lookup in internal APIs */
      g_hash_table_insert (workspace_manager->monitor_workspace_states,
                           monitor, state);

      /* Create initial workspaces for this monitor */
      for (i = 0; i < num_workspaces; i++)
        {
          MetaWorkspace *workspace = meta_workspace_new (workspace_manager);
          workspace->visible_on_monitor = monitor;
          workspace->monitor_index = i;

          /* Add to monitor's list (workspace already added to global pool by meta_workspace_new) */
          state->workspaces = g_list_append (state->workspaces, workspace);

          meta_topic (META_DEBUG_WORKSPACES,
                      "Created workspace monitor_index=%d global_index=%d for monitor_num=%d (pointer=%p)",
                      i, g_list_length (workspace_manager->workspaces) - 1,
                      meta_logical_monitor_get_number (monitor), monitor);
        }

      /* Activate first workspace on each monitor */
      if (state->workspaces)
        {
          state->active_workspace = state->workspaces->data;
          meta_topic (META_DEBUG_WORKSPACES,
                      "Activated workspace for monitor %d: monitor_index=%d, global_index=%d",
                      meta_logical_monitor_get_number (monitor),
                      state->active_workspace->monitor_index,
                      g_list_length (workspace_manager->workspaces) - 1);
        }
    }

  /* Set global active workspace to first monitor's first workspace */
  if (logical_monitors)
    {
      MetaLogicalMonitor *first_monitor = logical_monitors->data;
      MetaMonitorWorkspaceState *state =
        g_hash_table_lookup (workspace_manager->monitor_workspace_states,
                             first_monitor);

      if (state && state->active_workspace)
        {
          workspace_manager->active_workspace = state->active_workspace;
          meta_topic (META_DEBUG_WORKSPACES,
                      "Set global active workspace to: monitor_index=%d, global_index=%d",
                      state->active_workspace->monitor_index,
                      meta_workspace_index (state->active_workspace));
        }
    }

  meta_topic (META_DEBUG_WORKSPACES,
              "Per-monitor workspaces setup complete with %d monitors",
              g_list_length (logical_monitors));
}

/**
 * on_monitors_changed:
 * @monitor_manager: the monitor manager
 * @workspace_manager: the workspace manager
 *
 * Signal handler called when monitor configuration changes.
 * Sets up per-monitor workspaces if they haven't been initialized yet.
 */
static void
on_monitors_changed (MetaMonitorManager   *monitor_manager,
                     MetaWorkspaceManager *workspace_manager)
{
  GList *logical_monitors;

  if (!workspace_manager->per_monitor_workspaces)
    return;

  logical_monitors = meta_monitor_manager_get_logical_monitors (monitor_manager);
  if (!logical_monitors)
    {
      meta_topic (META_DEBUG_WORKSPACES,
                  "Monitors changed but no logical monitors available yet");
      return;
    }

  /* Check if we need to initialize */
  if (g_hash_table_size (workspace_manager->monitor_workspace_states) == 0)
    {
      meta_topic (META_DEBUG_WORKSPACES,
                  "Monitors became available (%d monitors), setting up per-monitor workspaces",
                  g_list_length (logical_monitors));
      meta_workspace_manager_setup_per_monitor_workspaces (workspace_manager);
    }
  else
    {
      /* TODO: Handle monitor hotplug - for now just log */
      meta_topic (META_DEBUG_WORKSPACES,
                  "Monitors changed (now %d monitors), per-monitor workspaces already set up",
                  g_list_length (logical_monitors));
    }
}

int
meta_workspace_manager_get_n_workspaces (MetaWorkspaceManager *workspace_manager)
{
  return g_list_length (workspace_manager->workspaces);
}

/**
 * meta_workspace_manager_get_workspace_by_index:
 * @workspace_manager: a #MetaWorkspaceManager
 * @index: index of one of the display's workspaces
 *
 * Gets the workspace object for one of a workspace manager's workspaces given the workspace
 * index. It's valid to call this function with an out-of-range index and it
 * will robustly return %NULL.
 *
 * Return value: (transfer none) (nullable): the workspace object with specified
 *   index, or %NULL if the index is out of range.
 */
MetaWorkspace *
meta_workspace_manager_get_workspace_by_index (MetaWorkspaceManager *workspace_manager,
                                               int                   idx)
{
  return g_list_nth_data (workspace_manager->workspaces, idx);
}

void
meta_workspace_manager_remove_workspace (MetaWorkspaceManager *workspace_manager,
                                         MetaWorkspace        *workspace,
                                         guint32               timestamp)
{
  GList *l;
  GList *next;
  MetaWorkspace *neighbour = NULL;
  int index;
  int active_index;
  gboolean active_index_changed;
  int new_num;

  l = g_list_find (workspace_manager->workspaces, workspace);
  if (!l)
    return;

  next = l->next;

  if (l->prev)
    neighbour = l->prev->data;
  else if (l->next)
    neighbour = l->next->data;
  else
    {
      /* Cannot remove the only workspace! */
      return;
    }

  meta_workspace_relocate_windows (workspace, neighbour);

  if (workspace == workspace_manager->active_workspace)
    meta_workspace_activate (neighbour, timestamp);

  /* To emit the signal after removing the workspace */
  index = meta_workspace_index (workspace);
  active_index = meta_workspace_manager_get_active_workspace_index (workspace_manager);
  active_index_changed = index < active_index;

  /* This also removes the workspace from the displays list
   * (and from per-monitor state if applicable) */
  meta_workspace_remove (workspace);

  new_num = g_list_length (workspace_manager->workspaces);

  if (!meta_prefs_get_dynamic_workspaces ())
    meta_prefs_set_num_workspaces (new_num);

  /* If deleting a workspace before the current workspace, the active
   * workspace index changes, so we need to update that hint */
  if (active_index_changed)
    g_signal_emit (workspace_manager,
                   workspace_manager_signals[ACTIVE_WORKSPACE_CHANGED],
                   0, NULL);

  for (l = next; l; l = l->next)
    {
      MetaWorkspace *w = l->data;
      meta_workspace_index_changed (w);
    }

  meta_display_queue_workarea_recalc (workspace_manager->display);

  g_signal_emit (workspace_manager,
                 workspace_manager_signals[WORKSPACE_REMOVED],
                 0, index);
  g_object_notify (G_OBJECT (workspace_manager), "n-workspaces");
}

/**
 * meta_workspace_manager_append_new_workspace:
 * @workspace_manager: a #MetaWorkspaceManager
 * @activate: %TRUE if the workspace should be switched to after creation
 * @timestamp: if switching to a new workspace, timestamp to be used when
 *   focusing a window on the new workspace. (Doesn't hurt to pass a valid
 *   timestamp when available even if not switching workspaces.)
 *
 * Append a new workspace to the workspace manager and (optionally) switch to that
 * display.
 *
 * Return value: (transfer none): the newly appended workspace.
 */
MetaWorkspace *
meta_workspace_manager_append_new_workspace (MetaWorkspaceManager *workspace_manager,
                                             gboolean              activate,
                                             guint32               timestamp)
{
  MetaWorkspace *w;
  int new_num;

  /* This also adds the workspace to the workspace manager list */
  w = meta_workspace_new (workspace_manager);

  if (!w)
    return NULL;

  if (activate)
    meta_workspace_activate (w, timestamp);

  new_num = g_list_length (workspace_manager->workspaces);

  if (!meta_prefs_get_dynamic_workspaces ())
    meta_prefs_set_num_workspaces (new_num);

  meta_display_queue_workarea_recalc (workspace_manager->display);

  g_signal_emit (workspace_manager, workspace_manager_signals[WORKSPACE_ADDED],
                 0, meta_workspace_index (w));
  g_object_notify (G_OBJECT (workspace_manager), "n-workspaces");

  return w;
}

void
meta_workspace_manager_update_num_workspaces (MetaWorkspaceManager *workspace_manager,
                                              guint32               timestamp,
                                              int                   new_num)
{
  int old_num;
  GList *l;
  int i = 0;
  GList *extras = NULL;
  MetaWorkspace *last_remaining = NULL;
  gboolean need_change_space = FALSE;

  g_assert (new_num > 0);

  if (g_list_length (workspace_manager->workspaces) == (guint) new_num)
    return;

  for (l = workspace_manager->workspaces; l; l = l->next)
    {
      MetaWorkspace *w = l->data;

      if (i >= new_num)
        extras = g_list_prepend (extras, w);
      else
        last_remaining = w;

      ++i;
    }
  old_num = i;

  g_assert (last_remaining);

  /* Get rid of the extra workspaces by moving all their windows
   * to last_remaining, then activating last_remaining if
   * one of the removed workspaces was active. This will be a bit
   * wacky if the config tool for changing number of workspaces
   * is on a removed workspace ;-)
   */
  for (l = extras; l; l = l->next)
    {
      MetaWorkspace *w = l->data;

      meta_workspace_relocate_windows (w, last_remaining);

      if (w == workspace_manager->active_workspace)
        need_change_space = TRUE;
    }

  if (need_change_space)
    meta_workspace_activate (last_remaining, timestamp);

  /* Should now be safe to free the workspaces */
  for (l = extras; l; l = l->next)
    {
      MetaWorkspace *w = l->data;

      meta_workspace_remove (w);
    }

  g_list_free (extras);

  for (i = old_num; i < new_num; i++)
    meta_workspace_new (workspace_manager);

  meta_display_queue_workarea_recalc (workspace_manager->display);

  for (i = old_num; i < new_num; i++)
    g_signal_emit (workspace_manager,
                   workspace_manager_signals[WORKSPACE_ADDED],
                   0, i);

  g_object_notify (G_OBJECT (workspace_manager), "n-workspaces");
}

/**
 * meta_workspace_manager_reorder_workspace:
 * @workspace_manager: a #MetaWorkspaceManager
 * @workspace: a #MetaWorkspace to reorder
 * @new_index: the new index of the passed workspace
 *
 * Reorder a workspace to a new index. If the workspace is currently active
 * the "active-workspace-changed" signal will be emitted.
 * If the workspace's index is the same as @new_index or the workspace
 * will not be found in the list, this function will return.
 *
 * Calling this function will also emit the "workspaces-reordered" signal.
 */
void
meta_workspace_manager_reorder_workspace (MetaWorkspaceManager *workspace_manager,
                                          MetaWorkspace        *workspace,
                                          int                   new_index)
{
  GList *l;
  GList *from, *to;
  int index;
  int active_index, new_active_index;

  g_return_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager));
  g_return_if_fail (new_index >= 0 &&
                    new_index < g_list_length (workspace_manager->workspaces));

  l = g_list_find (workspace_manager->workspaces, workspace);
  g_return_if_fail (l);

  index = meta_workspace_index (workspace);

  if (new_index == index)
    return;

  active_index =
    meta_workspace_manager_get_active_workspace_index (workspace_manager);

  workspace_manager->workspaces =
    g_list_remove_link (workspace_manager->workspaces, l);

  workspace_manager->workspaces =
    g_list_insert (workspace_manager->workspaces, l->data, new_index);

  g_list_free (l);

  new_active_index =
    meta_workspace_manager_get_active_workspace_index (workspace_manager);

  if (active_index != new_active_index)
    g_signal_emit (workspace_manager,
                   workspace_manager_signals[ACTIVE_WORKSPACE_CHANGED],
                   0, NULL);

  from = g_list_nth (workspace_manager->workspaces, MIN (new_index, index));
  to = g_list_nth (workspace_manager->workspaces, MAX (new_index, index));
  for (l = from; l != to->next; l = l->next)
    {
      MetaWorkspace *w = l->data;

      meta_workspace_index_changed (w);
    }

  meta_display_queue_workarea_recalc (workspace_manager->display);
  g_signal_emit (workspace_manager,
                 workspace_manager_signals[WORKSPACES_REORDERED], 0, NULL);
}

void
meta_workspace_manager_update_workspace_layout (MetaWorkspaceManager *workspace_manager,
                                                MetaDisplayCorner     starting_corner,
                                                gboolean              vertical_layout,
                                                int                   n_rows,
                                                int                   n_columns)
{
  g_return_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager));
  g_return_if_fail (n_rows > 0 || n_columns > 0);
  g_return_if_fail (n_rows != 0 && n_columns != 0);

  if (workspace_manager->workspace_layout_overridden)
    return;

  workspace_manager->vertical_workspaces = vertical_layout != FALSE;
  workspace_manager->starting_corner = starting_corner;
  workspace_manager->rows_of_workspaces = n_rows;
  workspace_manager->columns_of_workspaces = n_columns;

  meta_topic (META_DEBUG_WORKSPACES,
              "Workspace layout rows = %d cols = %d orientation = %d starting corner = %u",
              workspace_manager->rows_of_workspaces,
              workspace_manager->columns_of_workspaces,
              workspace_manager->vertical_workspaces,
              workspace_manager->starting_corner);
  g_object_notify (G_OBJECT (workspace_manager), "layout-columns");
  g_object_notify (G_OBJECT (workspace_manager), "layout-rows");
}

/**
 * meta_workspace_manager_override_workspace_layout:
 * @workspace_manager: a #MetaWorkspaceManager
 * @starting_corner: the corner at which the first workspace is found
 * @vertical_layout: if %TRUE the workspaces are laid out in columns rather than rows
 * @n_rows: number of rows of workspaces, or -1 to determine the number of rows from
 *   @n_columns and the total number of workspaces
 * @n_columns: number of columns of workspaces, or -1 to determine the number of columns from
 *   @n_rows and the total number of workspaces
 *
 * Explicitly set the layout of workspaces. Once this has been called, the contents of the
 * _NET_DESKTOP_LAYOUT property on the root window are completely ignored.
 */
void
meta_workspace_manager_override_workspace_layout (MetaWorkspaceManager *workspace_manager,
                                                  MetaDisplayCorner     starting_corner,
                                                  gboolean              vertical_layout,
                                                  int                   n_rows,
                                                  int                   n_columns)
{
  workspace_manager->workspace_layout_overridden = FALSE;

  meta_workspace_manager_update_workspace_layout (workspace_manager,
                                                  starting_corner,
                                                  vertical_layout,
                                                  n_rows,
                                                  n_columns);

  workspace_manager->workspace_layout_overridden = TRUE;
}

#ifdef WITH_VERBOSE_MODE
static const char *
meta_workspace_manager_corner_to_string (MetaDisplayCorner corner)
{
  switch (corner)
    {
    case META_DISPLAY_TOPLEFT:
      return "TopLeft";
    case META_DISPLAY_TOPRIGHT:
      return "TopRight";
    case META_DISPLAY_BOTTOMLEFT:
      return "BottomLeft";
    case META_DISPLAY_BOTTOMRIGHT:
      return "BottomRight";
    }

  return "Unknown";
}
#endif /* WITH_VERBOSE_MODE */

void
meta_workspace_manager_calc_workspace_layout (MetaWorkspaceManager *workspace_manager,
                                              int                   num_workspaces,
                                              int                   current_space,
                                              MetaWorkspaceLayout  *layout)
{
  int rows, cols;
  int grid_area;
  int *grid;
  int i, r, c;
  int current_row, current_col;

  rows = workspace_manager->rows_of_workspaces;
  cols = workspace_manager->columns_of_workspaces;
  if (rows <= 0 && cols <= 0)
    cols = num_workspaces;

  if (rows <= 0)
    rows = num_workspaces / cols + ((num_workspaces % cols) > 0 ? 1 : 0);
  if (cols <= 0)
    cols = num_workspaces / rows + ((num_workspaces % rows) > 0 ? 1 : 0);

  /* paranoia */
  if (rows < 1)
    rows = 1;
  if (cols < 1)
    cols = 1;

  g_assert (rows != 0 && cols != 0);

  grid_area = rows * cols;

  meta_topic (META_DEBUG_WORKSPACES,
              "Getting layout rows = %d cols = %d current = %d "
              "num_spaces = %d vertical = %s corner = %s",
              rows, cols, current_space, num_workspaces,
              workspace_manager->vertical_workspaces ? "(true)" : "(false)",
              meta_workspace_manager_corner_to_string (workspace_manager->starting_corner));

  /* ok, we want to setup the distances in the workspace array to go
   * in each direction. Remember, there are many ways that a workspace
   * array can be setup.
   * see http://www.freedesktop.org/standards/wm-spec/1.2/html/x109.html
   * and look at the _NET_DESKTOP_LAYOUT section for details.
   * For instance:
   */
  /* starting_corner = META_DISPLAY_TOPLEFT
   *  vertical_workspaces = 0                 vertical_workspaces=1
   *       1234                                    1357
   *       5678                                    2468
   *
   * starting_corner = META_DISPLAY_TOPRIGHT
   *  vertical_workspaces = 0                 vertical_workspaces=1
   *       4321                                    7531
   *       8765                                    8642
   *
   * starting_corner = META_DISPLAY_BOTTOMLEFT
   *  vertical_workspaces = 0                 vertical_workspaces=1
   *       5678                                    2468
   *       1234                                    1357
   *
   * starting_corner = META_DISPLAY_BOTTOMRIGHT
   *  vertical_workspaces = 0                 vertical_workspaces=1
   *       8765                                    8642
   *       4321                                    7531
   *
   */
  /* keep in mind that we could have a ragged layout, e.g. the "8"
   * in the above grids could be missing
   */


  grid = g_new (int, grid_area);

  i = 0;

  switch (workspace_manager->starting_corner)
    {
    case META_DISPLAY_TOPLEFT:
      if (workspace_manager->vertical_workspaces)
        {
          c = 0;
          while (c < cols)
            {
              r = 0;
              while (r < rows)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  ++r;
                }
              ++c;
            }
        }
      else
        {
          r = 0;
          while (r < rows)
            {
              c = 0;
              while (c < cols)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  ++c;
                }
              ++r;
            }
        }
      break;
    case META_DISPLAY_TOPRIGHT:
      if (workspace_manager->vertical_workspaces)
        {
          c = cols - 1;
          while (c >= 0)
            {
              r = 0;
              while (r < rows)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  ++r;
                }
              --c;
            }
        }
      else
        {
          r = 0;
          while (r < rows)
            {
              c = cols - 1;
              while (c >= 0)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  --c;
                }
              ++r;
            }
        }
      break;
    case META_DISPLAY_BOTTOMLEFT:
      if (workspace_manager->vertical_workspaces)
        {
          c = 0;
          while (c < cols)
            {
              r = rows - 1;
              while (r >= 0)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  --r;
                }
              ++c;
            }
        }
      else
        {
          r = rows - 1;
          while (r >= 0)
            {
              c = 0;
              while (c < cols)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  ++c;
                }
              --r;
            }
        }
      break;
    case META_DISPLAY_BOTTOMRIGHT:
      if (workspace_manager->vertical_workspaces)
        {
          c = cols - 1;
          while (c >= 0)
            {
              r = rows - 1;
              while (r >= 0)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  --r;
                }
              --c;
            }
        }
      else
        {
          r = rows - 1;
          while (r >= 0)
            {
              c = cols - 1;
              while (c >= 0)
                {
                  grid[r*cols+c] = i;
                  ++i;
                  --c;
                }
              --r;
            }
        }
      break;
    }

  if (i != grid_area)
    meta_bug ("did not fill in the whole workspace grid in %s (%d filled)",
              G_STRFUNC, i);

  current_row = 0;
  current_col = 0;
  r = 0;
  while (r < rows)
    {
      c = 0;
      while (c < cols)
        {
          if (grid[r*cols+c] == current_space)
            {
              current_row = r;
              current_col = c;
            }
          else if (grid[r*cols+c] >= num_workspaces)
            {
              /* flag nonexistent spaces with -1 */
              grid[r*cols+c] = -1;
            }
          ++c;
        }
      ++r;
    }

  layout->rows = rows;
  layout->cols = cols;
  layout->grid = grid;
  layout->grid_area = grid_area;
  layout->current_row = current_row;
  layout->current_col = current_col;

#ifdef WITH_VERBOSE_MODE
  if (meta_is_topic_enabled (META_DEBUG_WORKSPACES))
    {
      g_autoptr (GString) str = NULL;

      str = g_string_new ("Workspace layout:");
      r = 0;
      while (r < layout->rows)
        {
          g_string_append (str, "\n");
          c = 0;
          while (c < layout->cols)
            {
              if (r == layout->current_row &&
                  c == layout->current_col)
                {
                  g_string_append_printf (str, "*%2d ",
                                          layout->grid[r * layout->cols + c]);
                }
              else
                {
                  g_string_append_printf (str, "%3d ",
                                          layout->grid[r * layout->cols + c]);
                }
              ++c;
            }
          ++r;
        }
      meta_topic (META_DEBUG_WORKSPACES,
                  "%s", str->str);
    }
#endif /* WITH_VERBOSE_MODE */
}

void
meta_workspace_manager_free_workspace_layout (MetaWorkspaceLayout *layout)
{
  g_free (layout->grid);
}

static void
queue_windows_showing (MetaWorkspaceManager *workspace_manager)
{
  GSList *windows, *l;

  /* Must operate on all windows on display instead of just on the
   * active_workspace's window list, because the active_workspace's
   * window list may not contain the on_all_workspace windows.
   */
  windows = meta_display_list_windows (workspace_manager->display, META_LIST_DEFAULT);

  for (l = windows; l; l = l->next)
    {
      MetaWindow *w = l->data;

      meta_window_queue (w, META_QUEUE_CALC_SHOWING);
    }

  g_slist_free (windows);
}

void
meta_workspace_manager_minimize_all_on_active_workspace_except (MetaWorkspaceManager *workspace_manager,
                                                                MetaWindow           *keep)
{
  GList *l;

  for (l = workspace_manager->active_workspace->windows; l; l = l->next)
    {
      MetaWindow *w = l->data;

      if (w->has_minimize_func && w != keep)
        meta_window_minimize (w);
    }
}

void
meta_workspace_manager_show_desktop (MetaWorkspaceManager *workspace_manager,
                                     guint32               timestamp)
{
  GList *l;

  if (workspace_manager->active_workspace->showing_desktop)
    return;

  workspace_manager->active_workspace->showing_desktop = TRUE;

  queue_windows_showing (workspace_manager);

  /* Focus the most recently used META_WINDOW_DESKTOP window, if there is one;
   * see bug 159257.
   */
  for (l = workspace_manager->active_workspace->mru_list; l; l = l->next)
    {
      MetaWindow *w = l->data;

      if (w->type == META_WINDOW_DESKTOP)
        {
          meta_window_focus (w, timestamp);
          break;
        }
    }

  g_signal_emit (workspace_manager,
                 workspace_manager_signals[SHOWING_DESKTOP_CHANGED],
                 0, NULL);
}

void
meta_workspace_manager_unshow_desktop (MetaWorkspaceManager *workspace_manager)
{
  if (!workspace_manager->active_workspace->showing_desktop)
    return;

  workspace_manager->active_workspace->showing_desktop = FALSE;

  queue_windows_showing (workspace_manager);

  g_signal_emit (workspace_manager,
                 workspace_manager_signals[SHOWING_DESKTOP_CHANGED],
                 0, NULL);
}

/**
 * meta_workspace_manager_get_workspaces: (skip)
 * @workspace_manager: a #MetaWorkspaceManager
 *
 * Returns: (transfer none) (element-type Meta.Workspace): The workspaces for @display
 */
GList *
meta_workspace_manager_get_workspaces (MetaWorkspaceManager *workspace_manager)
{
  return workspace_manager->workspaces;
}

int
meta_workspace_manager_get_active_workspace_index (MetaWorkspaceManager *workspace_manager)
{
  MetaWorkspace *active = workspace_manager->active_workspace;

  if (!active)
    return -1;

  return meta_workspace_index (active);
}

/**
 * meta_workspace_manager_get_active_workspace:
 * @workspace_manager: A #MetaWorkspaceManager
 *
 * Returns: (transfer none): The current workspace
 */
MetaWorkspace *
meta_workspace_manager_get_active_workspace (MetaWorkspaceManager *workspace_manager)
{
  return workspace_manager->active_workspace;
}

void
meta_workspace_manager_workspace_switched (MetaWorkspaceManager *workspace_manager,
                                           int                   from,
                                           int                   to,
                                           MetaMotionDirection   direction)
{
  g_signal_emit (workspace_manager,
                 workspace_manager_signals[WORKSPACE_SWITCHED], 0,
                 from, to, direction);
}

static void
prefs_changed_callback (MetaPreference pref,
                        gpointer       data)
{
  MetaWorkspaceManager *workspace_manager = data;

  if ((pref == META_PREF_NUM_WORKSPACES ||
       pref == META_PREF_DYNAMIC_WORKSPACES) &&
      !meta_prefs_get_dynamic_workspaces ())
    {
      guint32 timestamp;
      int new_num;

      timestamp =
        meta_display_get_current_time_roundtrip (workspace_manager->display);
      new_num = meta_prefs_get_num_workspaces ();
      meta_workspace_manager_update_num_workspaces (workspace_manager,
                                                    timestamp, new_num);
    }
}

int
meta_workspace_manager_get_layout_columns (MetaWorkspaceManager *workspace_manager)
{
  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), -1);

  return workspace_manager->columns_of_workspaces;
}

int
meta_workspace_manager_get_layout_rows (MetaWorkspaceManager *workspace_manager)
{
  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), -1);

  return workspace_manager->rows_of_workspaces;
}

/* Per-monitor workspaces API */

/**
 * meta_workspace_manager_get_workspaces_for_logical_monitor:
 * @workspace_manager: A #MetaWorkspaceManager
 * @monitor: The logical monitor
 *
 * Internal function: Returns the list of workspaces visible on the given monitor in per-monitor
 * workspace mode. In classic (global) mode, returns NULL.
 *
 * Returns: (transfer none) (nullable): List of workspaces on the monitor, or NULL
 */
GList *
meta_workspace_manager_get_workspaces_for_logical_monitor (MetaWorkspaceManager *workspace_manager,
                                                           MetaLogicalMonitor   *monitor)
{
  MetaMonitorWorkspaceState *state;

  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), NULL);

  if (!is_per_monitor_mode (workspace_manager))
    return meta_workspace_manager_get_workspaces (workspace_manager);

  g_return_val_if_fail (monitor != NULL, NULL);

  state = g_hash_table_lookup (workspace_manager->monitor_workspace_states, monitor);
  if (!state)
    return NULL;

  return state->workspaces;
}

/**
 * meta_workspace_manager_get_active_workspace_for_logical_monitor:
 * @workspace_manager: A #MetaWorkspaceManager
 * @monitor: The logical monitor
 *
 * Internal function: Returns the currently active workspace on the given monitor in per-monitor
 * workspace mode. In classic (global) mode, returns the global active workspace.
 *
 * Returns: (transfer none) (nullable): Active workspace on the monitor
 */
MetaWorkspace *
meta_workspace_manager_get_active_workspace_for_logical_monitor (
  MetaWorkspaceManager *workspace_manager,
  MetaLogicalMonitor   *monitor)
{
  MetaMonitorWorkspaceState *state;

  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), NULL);

  if (!is_per_monitor_mode (workspace_manager))
    return workspace_manager->active_workspace;

  g_return_val_if_fail (monitor != NULL, NULL);

  state = g_hash_table_lookup (workspace_manager->monitor_workspace_states, monitor);
  if (!state)
    return NULL;

  return state->active_workspace;
}

/**
 * meta_workspace_manager_append_new_workspace_for_logical_monitor:
 * @workspace_manager: A #MetaWorkspaceManager
 * @monitor: The logical monitor
 * @activate: %TRUE to activate the new workspace
 * @timestamp: Timestamp for the activation
 *
 * Internal function: Creates a new workspace and associates it with the given monitor.
 * if per-monitor workspace mode is not enabled, behaves like meta_workspace_manager_append_new_workspace.
 *
 * Returns: (transfer none) (nullable): The newly created workspace, or NULL
 */
MetaWorkspace *
meta_workspace_manager_append_new_workspace_for_logical_monitor (
  MetaWorkspaceManager *workspace_manager,
  MetaLogicalMonitor   *monitor,
  gboolean              activate,
  guint32               timestamp)
{
  MetaMonitorWorkspaceState *state;
  MetaWorkspace *workspace;
  int monitor_number;

  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), NULL);

  if (!is_per_monitor_mode (workspace_manager))
    {
      workspace = meta_workspace_manager_append_new_workspace (workspace_manager,
                                                               activate,
                                                               timestamp);
      return workspace;
    }

  g_return_val_if_fail (monitor != NULL, NULL);

  monitor_number = meta_logical_monitor_get_number (monitor);
  state = g_hash_table_lookup (workspace_manager->monitor_workspace_states,
                               monitor);
  if (!state)
    {
      g_warning ("No workspace state found for monitor %d", monitor_number);
      return NULL;
    }

  /* Create new workspace */
  workspace = meta_workspace_new (workspace_manager);

  /* Associate with monitor */
  workspace->visible_on_monitor = monitor;
  workspace->monitor_index = g_list_length (state->workspaces);

  /* Add to monitor's workspace list */
  state->workspaces = g_list_append (state->workspaces, workspace);

  meta_topic (META_DEBUG_WORKSPACES,
              "Created workspace %d for monitor %d",
              meta_workspace_index (workspace),
              meta_logical_monitor_get_number (monitor));

  /* Emit workspace-added signal */
  g_signal_emit (workspace_manager,
                 workspace_manager_signals[WORKSPACE_ADDED], 0,
                 meta_workspace_index (workspace));

  if (activate)
    meta_workspace_activate (workspace, timestamp);

  return workspace;
}

/* Internal helper - gets monitor by index */
static MetaLogicalMonitor *
get_monitor_by_index (MetaWorkspaceManager *workspace_manager,
                      int                   monitor_index)
{
  MetaBackend *backend;
  MetaMonitorManager *monitor_manager;
  GList *logical_monitors;

  backend = meta_context_get_backend (meta_display_get_context (workspace_manager->display));
  monitor_manager = meta_backend_get_monitor_manager (backend);
  logical_monitors = meta_monitor_manager_get_logical_monitors (monitor_manager);

  return g_list_nth_data (logical_monitors, monitor_index);
}

/**
 * meta_workspace_manager_get_workspaces_for_monitor:
 * @workspace_manager: a #MetaWorkspaceManager
 * @monitor_index: index of the monitor
 *
 * Gets the list of workspaces associated with a specific monitor in per-monitor mode.
 * In classic mode, returns all workspaces.
 *
 * Returns: (transfer none) (element-type MetaWorkspace): List of workspaces for the monitor
 */
GList *
meta_workspace_manager_get_workspaces_for_monitor (MetaWorkspaceManager *workspace_manager,
                                                   int                   monitor_index)
{
  MetaLogicalMonitor *monitor;
  MetaMonitorWorkspaceState *state;

  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), NULL);

  /* Classic mode: return all workspaces */
  if (!workspace_manager->per_monitor_workspaces)
    return workspace_manager->workspaces;

  /* Per-monitor mode: return workspaces for specific monitor */
  monitor = get_monitor_by_index (workspace_manager, monitor_index);
  if (!monitor)
    {
      g_warning ("Invalid monitor index %d", monitor_index);
      return NULL;
    }

  meta_topic (META_DEBUG_WORKSPACES,
              "Looking up workspaces for monitor index %d (pointer=%p)",
              monitor_index, monitor);

  state = g_hash_table_lookup (workspace_manager->monitor_workspace_states,
                               monitor);
  if (!state)
    {
      g_warning ("No workspace state for monitor %d", monitor_index);
      return NULL;
    }

  return state->workspaces;
}

/**
 * meta_workspace_manager_get_active_workspace_for_monitor:
 * @workspace_manager: a #MetaWorkspaceManager
 * @monitor_index: index of the monitor
 *
 * Gets the currently active workspace on a specific monitor in per-monitor mode.
 * In classic mode, returns the global active workspace.
 *
 * Returns: (transfer none): Active workspace for the monitor
 */
MetaWorkspace *
meta_workspace_manager_get_active_workspace_for_monitor (MetaWorkspaceManager *workspace_manager,
                                                         int                   monitor_index)
{
  MetaLogicalMonitor *monitor;
  MetaMonitorWorkspaceState *state;

  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), NULL);

  /* Classic mode: return global active workspace */
  if (!workspace_manager->per_monitor_workspaces)
    return workspace_manager->active_workspace;

  /* Per-monitor mode: return active workspace for specific monitor */
  monitor = get_monitor_by_index (workspace_manager, monitor_index);
  if (!monitor)
    {
      g_warning ("Invalid monitor index %d", monitor_index);
      return workspace_manager->active_workspace;  /* Fallback */
    }

  state = g_hash_table_lookup (workspace_manager->monitor_workspace_states,
                               monitor);
  if (!state)
    {
      g_warning ("No workspace state for monitor %d", monitor_index);
      return workspace_manager->active_workspace;  /* Fallback */
    }

  return state->active_workspace;
}

/**
 * meta_workspace_manager_append_new_workspace_for_monitor:
 * @workspace_manager: a #MetaWorkspaceManager
 * @monitor_index: index of the monitor
 * @activate: whether to activate the new workspace
 * @timestamp: timestamp for the operation
 *
 * Creates a new workspace on a specific monitor in per-monitor mode.
 * In classic mode, creates a global workspace.
 *
 * Returns: (transfer none): The newly created workspace
 */
MetaWorkspace *
meta_workspace_manager_append_new_workspace_for_monitor (MetaWorkspaceManager *workspace_manager,
                                                         int                   monitor_index,
                                                         gboolean              activate,
                                                         guint32               timestamp)
{
  MetaLogicalMonitor *monitor;
  MetaMonitorWorkspaceState *state;
  MetaWorkspace *workspace;

  g_return_val_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager), NULL);

  /* Classic mode: delegate to regular append */
  if (!workspace_manager->per_monitor_workspaces)
    return meta_workspace_manager_append_new_workspace (workspace_manager, activate, timestamp);

  /* Per-monitor mode: create workspace for specific monitor */
  monitor = get_monitor_by_index (workspace_manager, monitor_index);
  if (!monitor)
    {
      g_warning ("Invalid monitor index %d, creating global workspace", monitor_index);
      return meta_workspace_manager_append_new_workspace (workspace_manager, activate, timestamp);
    }

  state = g_hash_table_lookup (workspace_manager->monitor_workspace_states,
                               monitor);
  if (!state)
    {
      g_warning ("No workspace state for monitor %d", monitor_index);
      return NULL;
    }

  /* Create new workspace */
  workspace = meta_workspace_new (workspace_manager);

  /* Associate with monitor */
  workspace->visible_on_monitor = monitor;
  workspace->monitor_index = g_list_length (state->workspaces);

  /* Add to monitor's workspace list */
  state->workspaces = g_list_append (state->workspaces, workspace);

  meta_topic (META_DEBUG_WORKSPACES,
              "Created workspace %d for monitor %d",
              meta_workspace_index (workspace),
              monitor_index);

  /* Emit workspace-added signal */
  g_signal_emit (workspace_manager,
                 workspace_manager_signals[WORKSPACE_ADDED], 0,
                 meta_workspace_index (workspace));
  g_object_notify (G_OBJECT (workspace_manager), "n-workspaces");

  if (activate)
    meta_workspace_activate (workspace, timestamp);

  return workspace;
}

/**
 * meta_workspace_manager_move_workspace_to_monitor:
 * @workspace_manager: a #MetaWorkspaceManager
 * @workspace: the workspace to move
 * @target_monitor_index: target monitor index
 * @timestamp: timestamp for the operation
 *
 * Moves a workspace from one monitor to another in per-monitor mode.
 * All windows on the workspace are moved to the target monitor.
 * In classic mode, this function does nothing.
 */
void
meta_workspace_manager_move_workspace_to_monitor (MetaWorkspaceManager *workspace_manager,
                                                  MetaWorkspace        *workspace,
                                                  int                   target_monitor_index,
                                                  guint32               timestamp)
{
  MetaLogicalMonitor *source_monitor, *target_monitor;
  MetaMonitorWorkspaceState *source_state, *target_state;
  GList *windows, *l;

  g_return_if_fail (META_IS_WORKSPACE_MANAGER (workspace_manager));
  g_return_if_fail (META_IS_WORKSPACE (workspace));

  /* Only supported in per-monitor mode */
  if (!workspace_manager->per_monitor_workspaces)
    {
      g_warning ("move_workspace_to_monitor only supported in per-monitor mode");
      return;
    }

  source_monitor = workspace->visible_on_monitor;
  if (!source_monitor)
    {
      g_warning ("Workspace not associated with any monitor");
      return;
    }

  target_monitor = get_monitor_by_index (workspace_manager, target_monitor_index);
  if (!target_monitor)
    {
      g_warning ("Invalid target monitor index %d", target_monitor_index);
      return;
    }

  /* Already on target monitor */
  if (source_monitor == target_monitor)
    return;

  source_state = g_hash_table_lookup (workspace_manager->monitor_workspace_states,
                                      source_monitor);
  target_state = g_hash_table_lookup (workspace_manager->monitor_workspace_states,
                                      target_monitor);

  if (!source_state || !target_state)
    {
      g_warning ("Missing workspace state for monitors");
      return;
    }

  meta_topic (META_DEBUG_WORKSPACES,
              "Moving workspace %d from monitor %d to monitor %d",
              meta_workspace_index (workspace),
              meta_logical_monitor_get_number (source_monitor),
              target_monitor_index);

  /* Remove from source monitor */
  source_state->workspaces = g_list_remove (source_state->workspaces, workspace);

  /* Update monitor indices for remaining workspaces on source monitor */
  for (l = source_state->workspaces; l; l = l->next)
    {
      MetaWorkspace *ws = l->data;
      ws->monitor_index = g_list_index (source_state->workspaces, ws);
    }

  /* Add to target monitor */
  target_state->workspaces = g_list_append (target_state->workspaces, workspace);
  workspace->visible_on_monitor = target_monitor;
  workspace->monitor_index = g_list_length (target_state->workspaces) - 1;

  /* Move all windows on this workspace to target monitor */
  windows = meta_workspace_list_windows (workspace);
  for (l = windows; l; l = l->next)
    {
      MetaWindow *window = l->data;

      /* Skip sticky windows - they appear on all monitors */
      if (window->on_all_workspaces)
        continue;

      meta_topic (META_DEBUG_WORKSPACES,
                  "Moving window %s to monitor %d with workspace",
                  window->desc,
                  target_monitor_index);

      /* Move window to target monitor */
      meta_window_move_to_monitor (window, target_monitor_index);
    }

  /* If the moved workspace was active on source monitor, activate another workspace there */
  if (source_state->active_workspace == workspace)
    {
      if (source_state->workspaces)
        {
          /* Activate first remaining workspace on source monitor */
          MetaWorkspace *fallback = source_state->workspaces->data;
          source_state->active_workspace = fallback;
          /* Note: workspace active property notification happens via meta_workspace_activate */
        }
      else
        {
          source_state->active_workspace = NULL;
        }
    }

  /* Emit signal for UI updates */
  g_signal_emit (workspace_manager,
                 workspace_manager_signals[WORKSPACES_REORDERED], 0);

  meta_topic (META_DEBUG_WORKSPACES,
              "Workspace %d moved to monitor %d successfully",
              meta_workspace_index (workspace),
              target_monitor_index);
}

