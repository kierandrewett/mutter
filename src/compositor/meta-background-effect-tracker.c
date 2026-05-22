/*
 * Copyright (C) 2026 Kristof Imeri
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

#include "compositor/meta-background-effect.h"

#include "backends/meta-stage-private.h"
#include "clutter/clutter-mutter.h"

struct _MetaBackgroundBlur
{
  ClutterActor *actor;
  MtkRegion *sample_region;
  MetaStageRedrawClipFilter *redraw_clip_filter;
};

static void
meta_background_blur_free (MetaBackgroundBlur *blur)
{
  g_clear_pointer (&blur->sample_region, mtk_region_unref);
  g_free (blur);
}

static MtkRegion *
transform_region_to_stage (ClutterActor    *actor,
                           MetaStage       *stage,
                           const MtkRegion *region)
{
  graphene_matrix_t actor_to_stage;

  clutter_actor_get_relative_transformation_matrix (actor,
                                                    CLUTTER_ACTOR (stage),
                                                    &actor_to_stage);
  if (!graphene_matrix_is_2d (&actor_to_stage))
    return NULL;

  return mtk_region_apply_matrix_transform_expand (region, &actor_to_stage);
}

static gboolean
regions_intersect (const MtkRegion *a,
                   const MtkRegion *b)
{
  g_autoptr (MtkRegion) intersection = NULL;

  intersection = mtk_region_copy (a);
  mtk_region_intersect (intersection, b);

  return !mtk_region_is_empty (intersection);
}

static gboolean
union_region_changed (MtkRegion       *region,
                      const MtkRegion *other)
{
  g_autoptr (MtkRegion) old_region = NULL;

  old_region = mtk_region_copy (region);
  mtk_region_union (region, other);

  return !mtk_region_equal (old_region, region);
}

static gboolean
meta_background_blur_expand_redraw_clip (MetaStage        *stage,
                                         ClutterStageView *stage_view,
                                         MtkRegion        *redraw_clip,
                                         gpointer          user_data)
{
  MetaBackgroundBlur *blur = user_data;
  g_autoptr (MtkRegion) sample_region = NULL;
  MtkRectangle view_layout;

  if (clutter_actor_get_stage (blur->actor) != CLUTTER_ACTOR (stage))
    return FALSE;

  if (!clutter_actor_is_effectively_on_stage_view (blur->actor, stage_view))
    return FALSE;

  clutter_stage_view_get_layout (stage_view, &view_layout);
  sample_region = transform_region_to_stage (blur->actor,
                                             stage,
                                             blur->sample_region);
  if (!sample_region)
    return FALSE;

  mtk_region_intersect_rectangle (sample_region, &view_layout);
  if (mtk_region_is_empty (sample_region))
    return FALSE;

  if (!regions_intersect (redraw_clip, sample_region))
    return FALSE;

  return union_region_changed (redraw_clip, sample_region);
}

MetaBackgroundBlur *
meta_background_effect_register_blur (ClutterActor    *actor,
                                      const MtkRegion *sample_region)
{
  ClutterActor *stage_actor;
  MetaBackgroundBlur *blur;

  g_return_val_if_fail (CLUTTER_IS_ACTOR (actor), NULL);
  g_return_val_if_fail (sample_region != NULL, NULL);

  stage_actor = clutter_actor_get_stage (actor);
  if (!stage_actor)
    return NULL;

  g_return_val_if_fail (META_IS_STAGE (stage_actor), NULL);

  blur = g_new0 (MetaBackgroundBlur, 1);
  blur->actor = actor;
  blur->sample_region = mtk_region_copy (sample_region);
  blur->redraw_clip_filter =
    meta_stage_add_redraw_clip_filter (META_STAGE (stage_actor),
                                       meta_background_blur_expand_redraw_clip,
                                       blur,
                                       NULL);

  return blur;
}

void
meta_background_effect_unregister_blur (MetaBackgroundBlur *blur)
{
  if (!blur)
    return;

  g_clear_pointer (&blur->redraw_clip_filter,
                   meta_stage_remove_redraw_clip_filter);
  meta_background_blur_free (blur);
}
