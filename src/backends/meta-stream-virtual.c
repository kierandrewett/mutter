/*
 * Copyright (C) 2021-2026 Red Hat Inc.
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

#include "backends/meta-stream-virtual.h"

#include "backends/meta-eis.h"
#include "backends/meta-logical-monitor-private.h"
#include "backends/meta-stream-source-virtual.h"
#include "backends/meta-virtual-monitor.h"

#include "meta-private-enum-types.h"

enum
{
  PROP_0,

  PROP_VIRTUAL_MONITOR,
  PROP_STREAM_VIRTUAL_FLAGS,

  N_PROPS
};

static GParamSpec *obj_props[N_PROPS];

struct _MetaStreamVirtual
{
  MetaStream parent;

  MetaVirtualMonitor *virtual_monitor;
  MetaStreamVirtualFlags flags;

  gulong virtual_monitor_destroy_handler_id;
};

static void meta_eis_viewport_iface_init (MetaEisViewportInterface *eis_viewport_iface);

G_DEFINE_TYPE_WITH_CODE (MetaStreamVirtual, meta_stream_virtual,
                         META_TYPE_STREAM,
                         G_IMPLEMENT_INTERFACE (META_TYPE_EIS_VIEWPORT,
                                                meta_eis_viewport_iface_init))

static gboolean
meta_stream_virtual_is_standalone (MetaEisViewport *viewport)
{
  return FALSE;
}

static const char *
meta_stream_virtual_get_mapping_id (MetaEisViewport *viewport)
{
  MetaStream *stream = META_STREAM (viewport);

  return meta_stream_get_mapping_id (stream);
}

static gboolean
meta_stream_virtual_get_position (MetaEisViewport *viewport,
                                  int             *out_x,
                                  int             *out_y)
{
  MetaStreamVirtual *stream_virtual =
    META_STREAM_VIRTUAL (viewport);
  MetaStream *stream = META_STREAM (stream_virtual);
  MetaStreamSource *source = meta_stream_get_source (stream);
  MetaStreamSourceVirtual *source_virtual =
    META_STREAM_SOURCE_VIRTUAL (source);
  MetaLogicalMonitor *logical_monitor =
    meta_stream_source_virtual_logical_monitor (source_virtual);
  MtkRectangle layout;

  layout = meta_logical_monitor_get_layout (logical_monitor);
  *out_x = layout.x;
  *out_y = layout.y;
  return TRUE;
}

static void
meta_stream_virtual_get_size (MetaEisViewport *viewport,
                              int             *out_width,
                              int             *out_height)
{
  MetaStreamVirtual *stream_virtual =
    META_STREAM_VIRTUAL (viewport);
  MetaStream *stream = META_STREAM (stream_virtual);
  MetaStreamSource *source = meta_stream_get_source (stream);
  MetaStreamSourceVirtual *source_virtual =
    META_STREAM_SOURCE_VIRTUAL (source);
  MetaLogicalMonitor *logical_monitor =
    meta_stream_source_virtual_logical_monitor (source_virtual);
  MtkRectangle layout;

  layout = meta_logical_monitor_get_layout (logical_monitor);
  *out_width = layout.width;
  *out_height = layout.height;
}

static double
meta_stream_virtual_get_physical_scale (MetaEisViewport *viewport)
{
  MetaStreamVirtual *stream_virtual =
    META_STREAM_VIRTUAL (viewport);
  MetaStream *stream = META_STREAM (stream_virtual);
  MetaStreamSource *source = meta_stream_get_source (stream);
  MetaStreamSourceVirtual *source_virtual =
    META_STREAM_SOURCE_VIRTUAL (source);
  MetaLogicalMonitor *logical_monitor =
    meta_stream_source_virtual_logical_monitor (source_virtual);

  return meta_logical_monitor_get_scale (logical_monitor);
}

static gboolean
meta_stream_virtual_transform_coordinate (MetaEisViewport *viewport,
                                          double           x,
                                          double           y,
                                          double          *out_x,
                                          double          *out_y)
{
  *out_x = x;
  *out_y = y;
  return TRUE;
}

static void
meta_eis_viewport_iface_init (MetaEisViewportInterface *eis_viewport_iface)
{
  eis_viewport_iface->is_standalone = meta_stream_virtual_is_standalone;
  eis_viewport_iface->get_mapping_id = meta_stream_virtual_get_mapping_id;
  eis_viewport_iface->get_position = meta_stream_virtual_get_position;
  eis_viewport_iface->get_size = meta_stream_virtual_get_size;
  eis_viewport_iface->get_physical_scale = meta_stream_virtual_get_physical_scale;
  eis_viewport_iface->transform_coordinate = meta_stream_virtual_transform_coordinate;
}

static MetaStreamSource *
meta_stream_virtual_create_source (MetaStream  *stream,
                                   GError     **error)
{
  MetaStreamVirtual *stream_virtual =
    META_STREAM_VIRTUAL (stream);
  MetaStreamSourceVirtual *source_virtual;

  source_virtual =
    meta_stream_source_virtual_new (stream_virtual,
                                    stream_virtual->virtual_monitor,
                                    stream_virtual->flags,
                                    error);
  if (!source_virtual)
    return NULL;

  return META_STREAM_SOURCE (source_virtual);
}

static gboolean
meta_stream_virtual_transform_position (MetaStream *stream,
                                        double      stream_x,
                                        double      stream_y,
                                        double     *x,
                                        double     *y)
{
  MetaStreamSource *source = meta_stream_get_source (stream);
  MetaStreamSourceVirtual *source_virtual =
    META_STREAM_SOURCE_VIRTUAL (source);
  ClutterStageView *view;
  MtkRectangle view_layout;

  if (!meta_stream_source_is_streaming (source))
    return FALSE;

  view = meta_stream_source_virtual_get_view (source_virtual);
  if (!view)
    return FALSE;

  clutter_stage_view_get_layout (view, &view_layout);
  *x = stream_x + view_layout.x;
  *y = stream_y + view_layout.y;

  return TRUE;
}

static void
meta_stream_virtual_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  MetaStreamVirtual *stream_virtual = META_STREAM_VIRTUAL (object);

  switch (prop_id)
    {
    case PROP_VIRTUAL_MONITOR:
      stream_virtual->virtual_monitor = g_value_get_object (value);
      break;
    case PROP_STREAM_VIRTUAL_FLAGS:
      stream_virtual->flags = g_value_get_flags (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_stream_virtual_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  MetaStreamVirtual *stream_virtual = META_STREAM_VIRTUAL (object);

  switch (prop_id)
    {
    case PROP_VIRTUAL_MONITOR:
      g_value_set_object (value, stream_virtual->virtual_monitor);
      break;
    case PROP_STREAM_VIRTUAL_FLAGS:
      g_value_set_flags (value, stream_virtual->flags);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
on_virtual_monitor_destroyed (MetaVirtualMonitor *virtual_monitor,
                              MetaStreamVirtual  *stream_virtual)
{
  meta_stream_stop (META_STREAM (stream_virtual));
}

static void
meta_stream_virtual_constructed (GObject *object)
{
  MetaStreamVirtual *stream_virtual = META_STREAM_VIRTUAL (object);

  stream_virtual->virtual_monitor_destroy_handler_id =
    g_signal_connect (stream_virtual->virtual_monitor, "destroy",
                      G_CALLBACK (on_virtual_monitor_destroyed),
                      stream_virtual);

  G_OBJECT_CLASS (meta_stream_virtual_parent_class)->constructed (object);
}

static void
meta_stream_virtual_finalize (GObject *object)
{
  MetaStreamVirtual *stream_virtual = META_STREAM_VIRTUAL (object);

  g_clear_signal_handler (&stream_virtual->virtual_monitor_destroy_handler_id,
                          stream_virtual->virtual_monitor);
  g_clear_object (&stream_virtual->virtual_monitor);

  G_OBJECT_CLASS (meta_stream_virtual_parent_class)->finalize (object);
}

static void
meta_stream_virtual_class_init (MetaStreamVirtualClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  MetaStreamClass *stream_class = META_STREAM_CLASS (klass);

  object_class->set_property = meta_stream_virtual_set_property;
  object_class->get_property = meta_stream_virtual_get_property;
  object_class->finalize = meta_stream_virtual_finalize;
  object_class->constructed = meta_stream_virtual_constructed;

  stream_class->create_source = meta_stream_virtual_create_source;
  stream_class->transform_position = meta_stream_virtual_transform_position;

  obj_props[PROP_VIRTUAL_MONITOR] =
    g_param_spec_object ("virtual-monitor", NULL, NULL,
                         META_TYPE_VIRTUAL_MONITOR,
                         G_PARAM_WRITABLE |
                         G_PARAM_CONSTRUCT_ONLY |
                         G_PARAM_STATIC_STRINGS);
  obj_props[PROP_STREAM_VIRTUAL_FLAGS] =
    g_param_spec_flags ("stream-virtual-flags", NULL, NULL,
                        META_TYPE_STREAM_VIRTUAL_FLAGS,
                        META_STREAM_VIRTUAL_FLAG_NONE,
                        G_PARAM_WRITABLE |
                        G_PARAM_CONSTRUCT_ONLY |
                        G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class,
                                     N_PROPS,
                                     obj_props);
}

static void
meta_stream_virtual_init (MetaStreamVirtual *stream_virtual)
{
}

static MetaVirtualMonitor *
create_virtual_monitor (MetaBackend  *backend,
                        GList        *mode_infos,
                        GError      **error)
{
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);
  g_autofree char *serial = NULL;
  g_autoptr (MetaVirtualMonitorInfo) info = NULL;

  serial = meta_generate_next_virtual_monitor_serial ();
  info = meta_virtual_monitor_info_new ("MetaVendor",
                                        "Virtual remote monitor",
                                        serial,
                                        mode_infos);

  return meta_monitor_manager_create_virtual_monitor (monitor_manager,
                                                      info,
                                                      error);
}

MetaStreamVirtual *
meta_stream_virtual_new_with_modes (MetaBackend           *backend,
                                    GList                 *mode_infos,
                                    MetaStreamCursorMode   cursor_mode,
                                    GError               **error)
{
  MetaVirtualMonitor *virtual_monitor;

  virtual_monitor = create_virtual_monitor (backend, mode_infos, error);
  return g_object_new (META_TYPE_STREAM_VIRTUAL,
                       "backend", backend,
                       "cursor-mode", cursor_mode,
                       "virtual-monitor", virtual_monitor,
                       "stream-virtual-flags", META_STREAM_VIRTUAL_FLAG_NONE,
                       NULL);
}

MetaStreamVirtual *
meta_stream_virtual_new_dynamic (MetaBackend           *backend,
                                 MetaStreamCursorMode   cursor_mode,
                                 GError               **error)
{
  MetaVirtualMonitor *virtual_monitor;

  virtual_monitor = create_virtual_monitor (backend, NULL, error);
  return g_object_new (META_TYPE_STREAM_VIRTUAL,
                       "backend", backend,
                       "cursor-mode", cursor_mode,
                       "virtual-monitor", virtual_monitor,
                       "stream-virtual-flags", META_STREAM_VIRTUAL_FLAG_DYNAMIC_SIZE,
                       NULL);
}

MetaStreamVirtual *
meta_stream_virtual_new_for_virtual_monitor (MetaBackend             *backend,
                                             MetaVirtualMonitor      *virtual_monitor,
                                             MetaStreamCursorMode     cursor_mode,
                                             MetaStreamVirtualFlags   flags,
                                             GError                 **error)
{
  return g_object_new (META_TYPE_STREAM_VIRTUAL,
                       "backend", backend,
                       "cursor-mode", cursor_mode,
                       "virtual-monitor", g_object_ref (virtual_monitor),
                       "stream-virtual-flags", flags,
                       NULL);
}
