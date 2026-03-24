/*
 * Copyright (C) 2026 Keith Harvey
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

/*
 * MetaPrimaryManager — preserves PRIMARY selection when the owner goes away.
 *
 * Mirrors MetaClipboardManager but for the PRIMARY selection (middle-click
 * paste). Without this, selecting text and then closing/unfocusing the source
 * app loses the selection on Wayland, unlike X11 where clipboard managers
 * handled this transparently.
 *
 * Key differences from the clipboard manager:
 *   - Text only (PRIMARY is almost always plain text)
 *   - Content expires after 30 seconds (PRIMARY is ephemeral by nature)
 *   - Smaller size limit (256KB vs 4MB for clipboard)
 */

#include "config.h"

#include "core/meta-primary-manager.h"
#include "core/meta-selection-private.h"
#include "meta/meta-selection-source-memory.h"

#define MAX_PRIMARY_SIZE (256 * 1024) /* 256KB */
#define PRIMARY_EXPIRY_MS (30 * 1000) /* 30 seconds */

static struct {
  const char *mimetype_glob;
  ssize_t max_transfer_size;
} supported_mimetypes[] = {
  /* Least to most preferred, matching MetaClipboardManager convention */
  { "TEXT",                     MAX_PRIMARY_SIZE },
  { "STRING",                   MAX_PRIMARY_SIZE },
  { "UTF8_STRING",              MAX_PRIMARY_SIZE },
  { "text/plain",               MAX_PRIMARY_SIZE },
  { "text/plain;charset=utf-8", MAX_PRIMARY_SIZE },
};

static gboolean
mimetype_match (const char *mimetype,
                int        *idx,
                gssize     *max_transfer_size)
{
  int i;

  for (i = 0; i < G_N_ELEMENTS (supported_mimetypes); i++)
    {
      if (g_pattern_match_simple (supported_mimetypes[i].mimetype_glob, mimetype))
        {
          *max_transfer_size = supported_mimetypes[i].max_transfer_size;
          *idx = i;
          return TRUE;
        }
    }

  return FALSE;
}

static gboolean
expiry_cb (gpointer data)
{
  MetaDisplay *display = data;

  /* PRIMARY content has expired — clear the preserved copy */
  g_clear_object (&display->primary_selection_source);
  g_clear_pointer (&display->saved_primary, g_bytes_unref);
  g_clear_pointer (&display->saved_primary_mimetype, g_free);
  display->primary_expiry_id = 0;

  return G_SOURCE_REMOVE;
}

static void
transfer_cb (MetaSelection *selection,
             GAsyncResult  *result,
             GOutputStream *output_stream)
{
  MetaDisplay *display = meta_selection_get_display (selection);
  g_autoptr (GOutputStream) output = output_stream;
  g_autoptr (GError) error = NULL;

  if (!meta_selection_transfer_finish (selection, result, &error))
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Failed to store primary selection: %s", error->message);

      return;
    }

  g_output_stream_close (output, NULL, NULL);
  display->saved_primary =
    g_memory_output_stream_steal_as_bytes (G_MEMORY_OUTPUT_STREAM (output));

  /* Reset expiry timer */
  g_clear_handle_id (&display->primary_expiry_id, g_source_remove);
  display->primary_expiry_id =
    g_timeout_add (PRIMARY_EXPIRY_MS, expiry_cb, display);
}

static void
owner_changed_cb (MetaSelection       *selection,
                  MetaSelectionType    selection_type,
                  MetaSelectionSource *new_owner,
                  MetaDisplay         *display)
{
  if (selection_type != META_SELECTION_PRIMARY)
    return;

  if (new_owner && new_owner != display->primary_selection_source)
    {
      GOutputStream *output;
      GList *mimetypes, *l;
      int best_idx = -1;
      const char *best = NULL;
      ssize_t transfer_size = -1;

      /* New selection source, find the best text mimetype to keep */
      g_cancellable_cancel (display->saved_primary_cancellable);
      g_clear_object (&display->saved_primary_cancellable);
      g_clear_object (&display->primary_selection_source);
      g_clear_pointer (&display->saved_primary_mimetype, g_free);
      g_clear_pointer (&display->saved_primary, g_bytes_unref);
      g_clear_handle_id (&display->primary_expiry_id, g_source_remove);

      mimetypes = meta_selection_get_mimetypes (selection, selection_type);

      for (l = mimetypes; l; l = l->next)
        {
          gssize max_transfer_size;
          int idx;

          if (!mimetype_match (l->data, &idx, &max_transfer_size))
            continue;

          if (best_idx < idx)
            {
              best_idx = idx;
              best = l->data;
              transfer_size = max_transfer_size;
            }
        }

      if (!best)
        {
          g_list_free_full (mimetypes, g_free);
          return;
        }

      display->saved_primary_mimetype = g_strdup (best);
      g_list_free_full (mimetypes, g_free);
      output = g_memory_output_stream_new_resizable ();
      display->saved_primary_cancellable = g_cancellable_new ();
      meta_selection_transfer_async (selection,
                                     META_SELECTION_PRIMARY,
                                     display->saved_primary_mimetype,
                                     transfer_size,
                                     output,
                                     display->saved_primary_cancellable,
                                     (GAsyncReadyCallback) transfer_cb,
                                     output);
    }
  else if (!new_owner && display->saved_primary)
    {
      g_autoptr (GError) error = NULL;
      g_autoptr (MetaSelectionSource) new_source = NULL;

      g_assert (display->saved_primary_mimetype != NULL);

      /* Old owner is gone, take over with our saved copy */
      new_source = meta_selection_source_memory_new (display->saved_primary_mimetype,
                                                     display->saved_primary,
                                                     &error);
      if (!new_source)
        {
          g_warning ("MetaPrimaryManager failed to create MetaSelectionSourceMemory: %s",
                     error->message);
          return;
        }

      g_set_object (&display->primary_selection_source, new_source);
      meta_selection_set_owner (selection, selection_type, new_source);
    }
}

void
meta_primary_manager_init (MetaDisplay *display)
{
  MetaSelection *selection;

  selection = meta_display_get_selection (display);
  g_signal_connect_after (selection, "owner-changed",
                          G_CALLBACK (owner_changed_cb), display);
}

void
meta_primary_manager_shutdown (MetaDisplay *display)
{
  MetaSelection *selection;

  g_cancellable_cancel (display->saved_primary_cancellable);
  g_clear_object (&display->saved_primary_cancellable);
  g_clear_object (&display->primary_selection_source);
  g_clear_pointer (&display->saved_primary, g_bytes_unref);
  g_clear_pointer (&display->saved_primary_mimetype, g_free);
  g_clear_handle_id (&display->primary_expiry_id, g_source_remove);
  selection = meta_display_get_selection (display);
  g_signal_handlers_disconnect_by_func (selection, owner_changed_cb, display);
}
