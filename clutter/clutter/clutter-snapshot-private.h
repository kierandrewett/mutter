/*
 * Copyright (C) 2024 Georges Basile Stavracas Neto <georges.stavracas@gmail.com>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include "clutter/clutter-snapshot.h"

ClutterSnapshot *
clutter_snapshot_new_onscreen (ClutterPaintContext *paint_context,
                               ClutterColorState   *color_state,
                               const CoglColor     *clear_color);

void
clutter_snapshot_push_pipeline (ClutterSnapshot *snapshot,
                                CoglPipeline    *pipeline);

void
clutter_snapshot_push_layer (ClutterSnapshot *snapshot,
                             CoglFramebuffer *framebuffer,
                             CoglPipeline    *pipeline);

ClutterPaintContext *
clutter_snapshot_get_paint_context (ClutterSnapshot *snapshot);
