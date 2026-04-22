/*
 * Copyright (C) 2021-2024 Red Hat Inc.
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

#include "remote-desktop-utils.h"

#include <gio/gio.h>
#include <gio/gunixinputstream.h>
#include <gio/gunixoutputstream.h>
#include <glib/gstdio.h>
#include <spa/param/format-utils.h>
#include <spa/param/props.h>
#include <spa/utils/result.h>
#include <stdint.h>
#include <sys/mman.h>

#include "backends/meta-fd-source.h"

enum
{
  SESSION_SELECTION_OWNER_CHANGED,

  N_SESSION_SIGNALS
};

static guint session_signals[N_SESSION_SIGNALS];

#define CURSOR_META_SIZE(width, height) \
 (sizeof(struct spa_meta_cursor) + \
  sizeof(struct spa_meta_bitmap) + width * height * 4)

typedef enum _KeymapType
{
  KEYMAP_TYPE_XKB = 0,
} KeymapType;

typedef enum _XkbKeymapFormat
{
  XKB_KEYMAP_FORMAT_XKB_TEXT_V1 = 1,
  XKB_KEYMAP_FORMAT_XKB_TEXT_V2 = 2,
} XkbKeymapFormat;

typedef struct _PipeWireSource
{
  GSource source;

  struct pw_loop *pipewire_loop;
} PipeWireSource;

G_DEFINE_TYPE (Session, session, G_TYPE_OBJECT)

static GSource *_pipewire_source;
static struct pw_context *_pipewire_context;
static struct pw_core *_pipewire_core;
static struct spa_hook _pipewire_core_listener;

static void on_selection_owner_changed_private (MetaDBusRemoteDesktopSession *proxy,
                                                GVariant                     *options,
                                                Session                      *session);

static void on_selection_owner_changed_fdo (MetaDBusFdoRemoteDesktop1Clipboard *proxy,
                                            GVariant                           *options,
                                            Session                            *session);

static void on_selection_transfer_private (MetaDBusRemoteDesktopSession *proxy,
                                           const char                   *mime_type,
                                           uint32_t                      serial,
                                           Session                      *session);

static void on_selection_transfer_fdo (MetaDBusFdoRemoteDesktop1Clipboard *proxy,
                                       const char                         *mime_type,
                                       uint32_t                            serial,
                                       GVariant                           *options,
                                       Session                            *session);

static gboolean
pipewire_loop_source_prepare (GSource *source,
                              int     *timeout)
{
  *timeout = -1;
  return FALSE;
}

static gboolean
pipewire_loop_source_dispatch (GSource     *source,
                               GSourceFunc  callback,
                               gpointer     user_data)
{
  PipeWireSource *pipewire_source = (PipeWireSource *) source;
  int result;

  result = pw_loop_iterate (pipewire_source->pipewire_loop, 0);
  if (result < 0)
    g_error ("pipewire_loop_iterate failed: %s", spa_strerror (result));

  return TRUE;
}

static void
pipewire_loop_source_finalize (GSource *source)
{
  PipeWireSource *pipewire_source = (PipeWireSource *) source;

  pw_loop_leave (pipewire_source->pipewire_loop);
  pw_loop_destroy (pipewire_source->pipewire_loop);
}

static GSourceFuncs pipewire_source_funcs =
{
  pipewire_loop_source_prepare,
  NULL,
  pipewire_loop_source_dispatch,
  pipewire_loop_source_finalize
};

static GSource *
create_pipewire_source (struct pw_loop *pipewire_loop)
{
  GSource *source;
  PipeWireSource *pipewire_source;

  source = g_source_new (&pipewire_source_funcs,
                         sizeof (PipeWireSource));

  pipewire_source = (PipeWireSource *) source;
  pipewire_source->pipewire_loop = pipewire_loop;

  g_source_add_unix_fd (source,
                        pw_loop_get_fd (pipewire_source->pipewire_loop),
                        G_IO_IN | G_IO_ERR);

  pw_loop_enter (pipewire_source->pipewire_loop);
  g_source_attach (source, NULL);

  return source;
}

static void
on_core_error (void       *user_data,
               uint32_t    id,
               int         seq,
               int         res,
               const char *message)
{
  g_error ("PipeWire core error: id:%u %s", id, message);
}

static const struct pw_core_events core_events = {
  PW_VERSION_CORE_EVENTS,
  .error = on_core_error,
};

void
init_pipewire (void)
{
  struct pw_loop *pipewire_loop;

  pw_init (NULL, NULL);

  pipewire_loop = pw_loop_new (NULL);
  g_assert_nonnull (pipewire_loop);

  _pipewire_source = create_pipewire_source (pipewire_loop);
  _pipewire_context = pw_context_new (pipewire_loop,
                                      NULL, 0);
  g_assert_nonnull (_pipewire_context);
  _pipewire_core = pw_context_connect (_pipewire_context, NULL, 0);
  g_assert_nonnull (_pipewire_core);

  pw_core_add_listener (_pipewire_core,
                        &_pipewire_core_listener,
                        &core_events,
                        NULL);
}

void
release_pipewire (void)
{
  g_clear_pointer (&_pipewire_core, pw_core_disconnect);
  g_clear_pointer (&_pipewire_context, pw_context_destroy);
  if (_pipewire_source)
    {
      g_source_destroy (_pipewire_source);
      g_source_unref (_pipewire_source);
      _pipewire_source = NULL;
    }
}

static void
on_stream_state_changed (void                 *user_data,
                         enum pw_stream_state  old,
                         enum pw_stream_state  state,
                         const char           *error)
{
  Stream *stream = user_data;

  g_debug ("New PipeWire stream (%u) state '%s'",
           stream->pipewire_node_id,
           pw_stream_state_as_string (state));

  switch (state)
    {
    case PW_STREAM_STATE_ERROR:
      g_warning ("PipeWire stream error: %s", error);
      break;
    case PW_STREAM_STATE_PAUSED:
    case PW_STREAM_STATE_STREAMING:
    case PW_STREAM_STATE_UNCONNECTED:
    case PW_STREAM_STATE_CONNECTING:
      break;
    }

  stream->state = state;
}

static void
on_stream_param_changed (void                 *user_data,
                         uint32_t              id,
                         const struct spa_pod *format)
{
  Stream *stream = user_data;
  uint8_t params_buffer[1024];
  struct spa_pod_builder pod_builder;
  const struct spa_pod *params[3];

  if (!format || id != SPA_PARAM_Format)
    return;

  spa_format_video_raw_parse (format, &stream->spa_format);

  pod_builder = SPA_POD_BUILDER_INIT (params_buffer, sizeof (params_buffer));

  params[0] = spa_pod_builder_add_object (
    &pod_builder,
    SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
    SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int (8, 1, 8),
    SPA_PARAM_BUFFERS_dataType, SPA_POD_Int (1 << SPA_DATA_MemFd),
    0);

  params[1] = spa_pod_builder_add_object (
    &pod_builder,
    SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
    SPA_PARAM_META_type, SPA_POD_Id (SPA_META_Header),
    SPA_PARAM_META_size, SPA_POD_Int (sizeof (struct spa_meta_header)),
    0);

  params[2] = spa_pod_builder_add_object (
    &pod_builder,
    SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
    SPA_PARAM_META_type, SPA_POD_Id (SPA_META_Cursor),
    SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int (CURSOR_META_SIZE (384, 384),
                                                   CURSOR_META_SIZE (1, 1),
                                                   CURSOR_META_SIZE (384, 384)),
    0);

  pw_stream_update_params (stream->pipewire_stream,
                           params, G_N_ELEMENTS (params));
}

static void
process_buffer_metadata (Stream            *stream,
                         struct spa_buffer *buffer)
{
  struct spa_meta_cursor *spa_meta_cursor;

  spa_meta_cursor = spa_buffer_find_meta_data (buffer, SPA_META_Cursor,
                                               sizeof *spa_meta_cursor);
  if (!spa_meta_cursor)
    return;

  if (!spa_meta_cursor_is_valid (spa_meta_cursor))
    return;

  stream->cursor_x = spa_meta_cursor->position.x;
  stream->cursor_y = spa_meta_cursor->position.y;
}

static void
sanity_check_memfd (struct spa_buffer *buffer)
{
  size_t size;

  size = buffer->datas[0].maxsize + buffer->datas[0].mapoffset;
  g_assert_cmpint (size, >, 0);
  g_assert_nonnull (buffer->datas[0].data);
}

static void
process_memfd_buffer (Stream           *stream,
                      struct pw_buffer *buffer)
{
  sanity_check_memfd (buffer->buffer);
  if (stream->buffer)
    pw_stream_queue_buffer (stream->pipewire_stream, stream->buffer);
  stream->buffer = buffer;
}

static void
process_buffer (Stream           *stream,
                struct pw_buffer *buffer)
{
  struct spa_buffer *spa_buffer = buffer->buffer;

  process_buffer_metadata (stream, buffer->buffer);

  if (spa_buffer->datas[0].chunk->size != 0)
    {
      if (spa_buffer->datas[0].type == SPA_DATA_MemFd)
        process_memfd_buffer (stream, buffer);
      else
        g_assert_not_reached ();
    }
}

static void
on_stream_process (void *user_data)
{
  Stream *stream = user_data;
  struct pw_buffer *next_buffer;
  struct pw_buffer *buffer = NULL;

  if (!stream->pipewire_stream)
    return;

  next_buffer = pw_stream_dequeue_buffer (stream->pipewire_stream);
  if (next_buffer)
    g_debug ("Dequeued buffer, queue previous");
  while (next_buffer)
    {

      buffer = next_buffer;
      next_buffer = pw_stream_dequeue_buffer (stream->pipewire_stream);

      if (next_buffer)
        {
          g_debug ("Dequeued another buffer, queuing previous");
          pw_stream_queue_buffer (stream->pipewire_stream, buffer);
        }
    }
  if (!buffer)
    return;

  process_buffer (stream, buffer);
  pw_stream_queue_buffer (stream->pipewire_stream, buffer);

  stream->buffer_count++;
}

static const struct pw_stream_events stream_events = {
  PW_VERSION_STREAM_EVENTS,
  .state_changed = on_stream_state_changed,
  .param_changed = on_stream_param_changed,
  .process = on_stream_process,
};

static void
stream_connect (Stream *stream)
{
  struct pw_stream *pipewire_stream;
  uint8_t params_buffer[1024];
  struct spa_pod_builder pod_builder;
  struct spa_rectangle rect;
  struct spa_rectangle min_rect;
  struct spa_rectangle max_rect;
  struct spa_fraction min_framerate;
  struct spa_fraction max_framerate;
  const struct spa_pod *params[2];
  int ret;

  pipewire_stream = pw_stream_new (_pipewire_core,
                                   "mutter-test-pipewire-stream",
                                   NULL);

  switch (stream->stream_type)
    {
    case STREAM_TYPE_VIRTUAL:
      rect = SPA_RECTANGLE (stream->virtual.target_width,
                            stream->virtual.target_height);
      min_framerate = SPA_FRACTION (1, 1);
      max_framerate = SPA_FRACTION (30, 1);

      pod_builder = SPA_POD_BUILDER_INIT (params_buffer, sizeof (params_buffer));
      params[0] = spa_pod_builder_add_object (
        &pod_builder,
        SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id (SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id (SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_Id (SPA_VIDEO_FORMAT_BGRx),
        SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle (&rect),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction (&SPA_FRACTION(0, 1)),
        SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction (&min_framerate,
                                                                      &min_framerate,
                                                                      &max_framerate),
        0);
      break;
    case STREAM_TYPE_MONITOR:
      min_rect = SPA_RECTANGLE (1, 1);
      max_rect = SPA_RECTANGLE (INT32_MAX, INT32_MAX);
      min_framerate = SPA_FRACTION (1, 1);
      max_framerate = SPA_FRACTION (30, 1);

      pod_builder = SPA_POD_BUILDER_INIT (params_buffer, sizeof (params_buffer));
      params[0] = spa_pod_builder_add_object (
        &pod_builder,
        SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id (SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id (SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_Id (SPA_VIDEO_FORMAT_BGRx),
        SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle (&min_rect,
                                                               &min_rect,
                                                               &max_rect),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction (&SPA_FRACTION(0, 1)),
        SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction (&min_framerate,
                                                                      &min_framerate,
                                                                      &max_framerate),
        0);
      break;
    }

  stream->pipewire_stream = pipewire_stream;

  pw_stream_add_listener (pipewire_stream,
                          &stream->pipewire_stream_listener,
                          &stream_events,
                          stream);

  ret = pw_stream_connect (stream->pipewire_stream,
                           PW_DIRECTION_INPUT,
                           stream->pipewire_node_id,
                           (PW_STREAM_FLAG_AUTOCONNECT |
                            PW_STREAM_FLAG_MAP_BUFFERS),
                           params, 1);
  if (ret < 0)
    g_error ("Failed to connect PipeWire stream: %s", g_strerror (-ret));
}

void
stream_resize (Stream *stream,
               int     width,
               int     height)
{
  uint8_t params_buffer[1024];
  struct spa_pod_builder pod_builder;
  const struct spa_pod *params[1];
  struct spa_rectangle rect;

  stream->virtual.target_width = width;
  stream->virtual.target_height = height;

  rect = SPA_RECTANGLE (width, height);

  pod_builder = SPA_POD_BUILDER_INIT (params_buffer, sizeof (params_buffer));

  params[0] = spa_pod_builder_add_object (
    &pod_builder,
    SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
    SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle (&rect),
    0);

  pw_stream_update_params (stream->pipewire_stream,
                           params, G_N_ELEMENTS (params));
}

void
stream_wait_for_render (Stream *stream)
{
  int initial_buffer_count = stream->buffer_count;

  g_debug ("Waiting for new buffer");
  while (stream->buffer_count == initial_buffer_count)
    g_main_context_iteration (NULL, TRUE);
}

static void
on_pipewire_stream_added (MetaDBusScreenCastStream *proxy,
                          unsigned int              node_id,
                          Stream                   *stream)
{
  stream->pipewire_node_id = (uint32_t) node_id;
  stream_connect (stream);
}

static Stream *
stream_new_virtual (const char *path,
                    int         width,
                    int         height,
                    CursorMode  cursor_mode)
{
  Stream *stream;
  GError *error = NULL;

  stream = g_new0 (Stream, 1);
  stream->stream_type = STREAM_TYPE_VIRTUAL;
  stream->cursor_mode = cursor_mode;
  stream->virtual.target_width = width;
  stream->virtual.target_height = height;

  stream->proxy = meta_dbus_screen_cast_stream_proxy_new_for_bus_sync (
    G_BUS_TYPE_SESSION,
    G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
    "org.gnome.Mutter.ScreenCast",
    path,
    NULL,
    &error);
  if (!stream->proxy)
    g_error ("Failed to acquire proxy: %s", error->message);

  g_signal_connect (stream->proxy, "pipewire-stream-added",
                    G_CALLBACK (on_pipewire_stream_added),
                    stream);

  return stream;
}

static Stream *
stream_new_monitor (const char *path,
                    CursorMode  cursor_mode)
{
  Stream *stream;
  GError *error = NULL;

  stream = g_new0 (Stream, 1);
  stream->stream_type = STREAM_TYPE_MONITOR;
  stream->cursor_mode = cursor_mode;

  stream->proxy = meta_dbus_screen_cast_stream_proxy_new_for_bus_sync (
    G_BUS_TYPE_SESSION,
    G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
    "org.gnome.Mutter.ScreenCast",
    path,
    NULL,
    &error);
  if (!stream->proxy)
    g_error ("Failed to acquire proxy: %s", error->message);

  g_signal_connect (stream->proxy, "pipewire-stream-added",
                    G_CALLBACK (on_pipewire_stream_added),
                    stream);

  return stream;
}

static Stream *
stream_new_fdo (Monitor    *monitor,
                const char *id,
                int         width,
                int         height,
                CursorMode  cursor_mode,
                GVariant   *info)
{
  Stream *stream;
  uint32_t node_id;

  stream = g_new0 (Stream, 1);
  stream->monitor = monitor;
  stream->id = g_strdup (id);
  stream->stream_type = STREAM_TYPE_VIRTUAL;
  stream->cursor_mode = cursor_mode;
  stream->virtual.target_width = width;
  stream->virtual.target_height = height;

  g_assert_true (g_variant_lookup (info, "node-id", "u", &node_id, NULL));
  stream->pipewire_node_id = node_id;
  stream_connect (stream);

  return stream;
}

void
stream_free (Stream *stream)
{
  if (stream->id)
    {
      GError *error = NULL;

      if (!meta_dbus_fdo_remote_desktop1_monitor_call_close_pipe_wire_stream_sync (
            stream->monitor->proxy,
            stream->id,
            NULL,
            &error))
        g_error ("Failed to close PipeWire stream: %s", error->message);
    }
  g_clear_pointer (&stream->id, g_free);
  g_clear_pointer (&stream->pipewire_stream, pw_stream_destroy);
  g_clear_object (&stream->proxy);
  g_free (stream);
}

void
session_notify_absolute_pointer (Session *session,
                                 Stream  *stream,
                                 double   x,
                                 double   y)
{
  GError *error = NULL;

  if (!meta_dbus_remote_desktop_session_call_notify_pointer_motion_absolute_sync (
        session->remote_desktop_session_proxy,
        g_dbus_proxy_get_object_path (G_DBUS_PROXY (stream->proxy)),
        x, y, NULL, &error))
    g_error ("Failed to send absolute pointer motion event: %s", error->message);
}

static gboolean
ei_source_prepare (gpointer user_data)
{
  Session *session = user_data;
  struct ei_event *ei_event;
  gboolean retval;

  ei_event = ei_peek_event (session->ei);
  retval = !!ei_event;
  ei_event_unref (ei_event);

  return retval;
}

static void
process_ei_event (Session         *session,
                  struct ei_event *ei_event)
{
  g_debug ("Processing event %s",
           ei_event_type_to_string (ei_event_get_type (ei_event)));

  switch (ei_event_get_type (ei_event))
    {
    case EI_EVENT_SEAT_ADDED:
      {
        struct ei_seat *ei_seat = ei_event_get_seat (ei_event);
        size_t i;

        g_assert_null (session->ei_seat);
        session->ei_seat = ei_seat;

        for (i = 0; i < session->seat_caps->len; i++)
          {
            enum ei_device_capability cap =
              g_array_index (session->seat_caps, enum ei_device_capability, i);

            g_assert_true (ei_seat_has_capability (ei_seat, cap));
            ei_seat_bind_capabilities (ei_seat, cap, NULL);
          }
        break;
      }
    case EI_EVENT_SEAT_REMOVED:
      {
        g_assert_true (session->ei_seat == ei_event_get_seat (ei_event));

        session->ei_seat = NULL;
        break;
      }
    case EI_EVENT_DEVICE_RESUMED:
      {
        struct ei_device *ei_device = ei_event_get_device (ei_event);

        if (ei_device_has_capability (ei_device, EI_DEVICE_CAP_POINTER) ||
            ei_device_has_capability (ei_device, EI_DEVICE_CAP_POINTER_ABSOLUTE))
          session->pointer = ei_device;
        else if (ei_device_has_capability (ei_device, EI_DEVICE_CAP_KEYBOARD))
          session->keyboard = ei_device;

        ei_device_start_emulating (ei_event_get_device (ei_event),
                                   ++session->ei_sequence);
        break;
      }
    case EI_EVENT_DEVICE_REMOVED:
      {
        struct ei_device *ei_device = ei_event_get_device (ei_event);

        if (ei_device == session->pointer)
          session->pointer = NULL;
        if (ei_device == session->keyboard)
          session->keyboard = NULL;
        break;
      }
    case EI_EVENT_PONG:
      {
        g_assert_true (session->ping == ei_event_pong_get_ping (ei_event));
        g_clear_pointer (&session->ping, ei_ping_unref);
      }
    default:
      break;
    }
}

static gboolean
ei_source_dispatch (gpointer user_data)
{
  Session *session = user_data;
  struct ei_event *ei_event;

  ei_event = ei_get_event (session->ei);
  if (!ei_event)
    {
      ei_dispatch (session->ei);

      ei_event = ei_get_event (session->ei);
      if (!ei_event)
        return G_SOURCE_CONTINUE;
    }

  process_ei_event (session, ei_event);
  ei_event_unref (ei_event);

  return G_SOURCE_CONTINUE;
}

static void
log_handler (struct ei             *ei,
             enum ei_log_priority   priority,
             const char            *message,
             struct ei_log_context *ctx)
{
  int message_length = strlen (message);

  if (priority >= EI_LOG_PRIORITY_ERROR)
    g_critical ("libei: %.*s", message_length, message);
  else if (priority >= EI_LOG_PRIORITY_WARNING)
    g_warning ("libei: %.*s", message_length, message);
  else if (priority >= EI_LOG_PRIORITY_INFO)
    g_info ("libei: %.*s", message_length, message);
  else
    g_debug ("libei: %.*s", message_length, message);
}

void
session_connect_to_eis (Session *session)
{
  GVariantBuilder builder;
  GVariant *options;
  g_autoptr (GVariant) fd_variant = NULL;
  g_autoptr (GUnixFDList) fd_list = NULL;
  GError *error = NULL;
  int fd;
  struct ei *ei;
  int ret;

  g_variant_builder_init (&builder, G_VARIANT_TYPE_VARDICT);
  options = g_variant_builder_end (&builder);

  if (session->remote_desktop_session_proxy)
    {
      MetaDBusRemoteDesktopSession *proxy =
        session->remote_desktop_session_proxy;

      if (!meta_dbus_remote_desktop_session_call_connect_to_eis_sync (proxy,
                                                                      options,
                                                                      NULL,
                                                                      &fd_variant,
                                                                      &fd_list,
                                                                      NULL, &error))
        g_error ("Failed to connect to EIS: %s", error->message);
    }
  else
    {
      MetaDBusFdoRemoteDesktop1Session *proxy =
        session->remote_desktop1_session_proxy;

      if (!meta_dbus_fdo_remote_desktop1_session_call_connect_to_eis_sync (proxy,
                                                                       options,
                                                                       NULL,
                                                                       &fd_variant,
                                                                       &fd_list,
                                                                       NULL, &error))
        g_error ("Failed to connect to EIS: %s", error->message);
    }

  fd = g_unix_fd_list_get (fd_list, g_variant_get_handle (fd_variant), &error);
  if (fd == -1)
    g_error ("Failed to get EIS file descriptor: %s", error->message);

  ei = ei_new_sender (session);
  ei_log_set_handler (ei, log_handler);
  ei_log_set_priority (ei, EI_LOG_PRIORITY_DEBUG);

  ret = ei_setup_backend_fd (ei, fd);
  if (ret < 0)
    g_error ("Failed to setup libei backend: %s", g_strerror (errno));

  session->ei = ei;
  session->ei_source = meta_create_fd_source (ei_get_fd (ei),
                                              "libei",
                                              ei_source_prepare,
                                              ei_source_dispatch,
                                              session,
                                              NULL);
  g_source_attach (session->ei_source, NULL);
  g_source_unref (session->ei_source);
}

static int
find_seat_capability_index (Session                   *session,
                            enum ei_device_capability  cap)
{
  int i;

  for (i = 0; i < session->seat_caps->len; i++)
    {
      enum ei_device_capability device_cap =
        g_array_index (session->seat_caps, enum ei_device_capability, i);

      if (device_cap == cap)
        return i;
    }

  return -1;
}

static gboolean
has_seat_capability (Session                   *session,
                     enum ei_device_capability  cap)
{
  return find_seat_capability_index (session, cap) >= 0;
}

void
session_add_seat_capability (Session                   *session,
                             enum ei_device_capability  cap)
{
  g_assert_false (has_seat_capability (session, cap));
  g_array_append_val (session->seat_caps, cap);

  if (session->ei_seat)
    ei_seat_bind_capabilities (session->ei_seat, cap, NULL);
}

void
session_remove_seat_capability (Session                   *session,
                                enum ei_device_capability  cap)
{
  g_assert_true (has_seat_capability (session, cap));
  g_array_remove_index (session->seat_caps,
                        find_seat_capability_index (session, cap));

  if (session->ei_seat)
    ei_seat_unbind_capabilities (session->ei_seat, cap, NULL);
}

void
session_ei_roundtrip (Session *session)
{
  g_assert_null (session->ping);

  session->ping = ei_new_ping (session->ei);
  ei_ping (session->ping);

  while (session->ping)
    g_main_context_iteration (NULL, TRUE);
}

void
session_start (Session *session)
{
  GError *error = NULL;

  if (session->remote_desktop_session_proxy)
    {
      if (!meta_dbus_remote_desktop_session_call_start_sync (
          session->remote_desktop_session_proxy,
          NULL,
          &error))
        g_error ("Failed to start session: %s", error->message);
    }
  else
    {
      if (!meta_dbus_screen_cast_session_call_start_sync (
          session->screen_cast_session_proxy,
          NULL,
          &error))
        g_error ("Failed to start session: %s", error->message);
    }
}

void
session_stop (Session *session)
{
  GError *error = NULL;

  g_clear_pointer (&session->ei, ei_unref);
  g_clear_pointer (&session->ei_source, g_source_destroy);
  g_clear_pointer (&session->seat_caps, g_array_unref);
  g_clear_pointer (&session->monitors, g_hash_table_unref);

  if (session->remote_desktop_session_proxy)
    {
      if (!meta_dbus_remote_desktop_session_call_stop_sync (
          session->remote_desktop_session_proxy,
          NULL,
          &error))
        g_error ("Failed to stop session: %s", error->message);
    }
  else if (session->screen_cast_session_proxy)
    {
      if (!meta_dbus_screen_cast_session_call_stop_sync (
          session->screen_cast_session_proxy,
          NULL,
          &error))
        g_error ("Failed to stop session: %s", error->message);
    }
  else if (session->remote_desktop1_session_proxy)
    {
      GVariantBuilder options_builder;

      g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
      if (!meta_dbus_fdo_remote_desktop1_session_call_destroy_sync (
          session->remote_desktop1_session_proxy,
          g_variant_builder_end (&options_builder),
          NULL,
          &error))
        g_error ("Failed to stop session: %s", error->message);
    }
}

Stream *
session_record_virtual (Session    *session,
                        int         width,
                        int         height,
                        CursorMode  cursor_mode)
{
  GVariantBuilder properties_builder;
  GVariant *properties_variant;
  GError *error = NULL;
  g_autofree char *stream_path = NULL;
  Stream *stream;

  g_assert_cmpint (session->type, ==, REMOTE_DESKTOP_TYPE_PRIVATE);

  g_variant_builder_init (&properties_builder, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&properties_builder, "{sv}",
                         "cursor-mode",
                         g_variant_new_uint32 (cursor_mode));
  properties_variant = g_variant_builder_end (&properties_builder);

  if (!meta_dbus_screen_cast_session_call_record_virtual_sync (
        session->screen_cast_session_proxy,
        properties_variant,
        &stream_path,
        NULL,
        &error))
    g_error ("Failed to create session: %s", error->message);

  stream = stream_new_virtual (stream_path, width, height, cursor_mode);
  g_assert_nonnull (stream);
  return stream;
}

Stream *
session_record_monitor (Session    *session,
                        const char *connector,
                        CursorMode  cursor_mode)
{
  GVariantBuilder properties_builder;
  GVariant *properties_variant;
  GError *error = NULL;
  g_autofree char *stream_path = NULL;
  Stream *stream;

  g_variant_builder_init (&properties_builder, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&properties_builder, "{sv}",
                         "cursor-mode",
                         g_variant_new_uint32 (cursor_mode));
  properties_variant = g_variant_builder_end (&properties_builder);

  if (!meta_dbus_screen_cast_session_call_record_monitor_sync (
        session->screen_cast_session_proxy,
        connector ? connector : "",
        properties_variant,
        &stream_path,
        NULL,
        &error))
    g_error ("Failed to create session: %s", error->message);

  stream = stream_new_monitor (stream_path, cursor_mode);
  g_assert_nonnull (stream);
  return stream;
}

Monitor *
session_create_virtual_monitor (Session *session)
{
  GVariantBuilder properties_builder;
  GVariant *properties_variant;
  GError *error = NULL;
  g_autofree char *monitor_path = NULL;
  Monitor *monitor;

  g_assert_cmpint (session->type, ==, REMOTE_DESKTOP_TYPE_FDO);

  g_variant_builder_init (&properties_builder, G_VARIANT_TYPE ("a{sv}"));
  properties_variant = g_variant_builder_end (&properties_builder);

  if (!meta_dbus_fdo_remote_desktop1_session_call_create_virtual_monitor_sync (
        session->remote_desktop1_session_proxy,
        properties_variant,
        &monitor_path,
        NULL,
        &error))
    g_error ("Failed to create session: %s", error->message);

  while (TRUE)
    {
      monitor = g_hash_table_lookup (session->monitors, monitor_path);
      if (monitor)
        return monitor;

      g_main_context_iteration (NULL, TRUE);
    }

  return monitor;
}

const char *
session_get_object_path (Session *session)
{
  GDBusProxy *proxy = NULL;

  if (session->remote_desktop_session_proxy)
    proxy = G_DBUS_PROXY (session->remote_desktop_session_proxy);
  else if (session->screen_cast_session_proxy)
    proxy = G_DBUS_PROXY (session->screen_cast_session_proxy);
  else if (session->remote_desktop1_session_proxy)
    proxy = G_DBUS_PROXY (session->remote_desktop1_session_proxy);
  else
    g_assert_not_reached ();

  return g_dbus_proxy_get_object_path (proxy);
}

Session *
session_new_private (MetaDBusRemoteDesktopSession *remote_desktop_session_proxy,
                     MetaDBusScreenCastSession    *screen_cast_session_proxy)
{
  Session *session;
  GVariantBuilder options_builder;
  GError *error = NULL;

  session = g_object_new (TEST_TYPE_SESSION, NULL);
  session->type = REMOTE_DESKTOP_TYPE_PRIVATE;
  session->remote_desktop_session_proxy = remote_desktop_session_proxy;
  session->screen_cast_session_proxy = screen_cast_session_proxy;
  session->seat_caps = g_array_new (FALSE, FALSE, sizeof (enum ei_device_capability));

  g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
  meta_dbus_remote_desktop_session_call_enable_clipboard_sync (
    remote_desktop_session_proxy,
    g_variant_builder_end (&options_builder),
    NULL, &error);
  g_assert_no_error (error);

  g_signal_connect (session->remote_desktop_session_proxy,
                    "selection-owner-changed",
                    G_CALLBACK (on_selection_owner_changed_private),
                    session);
  g_signal_connect (session->remote_desktop_session_proxy,
                    "selection-transfer",
                    G_CALLBACK (on_selection_transfer_private),
                    session);

  return session;
}

static void
monitor_added (Session     *session,
               GDBusObject *object)
{
  const char *path = g_dbus_object_get_object_path (object);
  Monitor *monitor;

  g_debug ("Monitor %s added", path);

  monitor = monitor_new (session, path);
  g_hash_table_insert (session->monitors, g_strdup (path), monitor);
}

static void
monitor_removed (Session     *session,
                 GDBusObject *object)
{
  const char *path = g_dbus_object_get_object_path (object);
  g_debug ("Monitor %s removed", path);

  g_hash_table_remove (session->monitors,
                       g_dbus_object_get_object_path (object));
}

static void
on_session_object_added (GDBusObjectManager *object_manager,
                         GDBusObject        *object,
                         Session            *session)
{
  g_autoptr (GDBusInterface) interface = NULL;

  interface =
    g_dbus_object_get_interface (object,
                                 "org.freedesktop.RemoteDesktop1.Monitor");
  if (interface)
    monitor_added (session, object);
}

static void
on_session_object_removed (GDBusObjectManager *object_manager,
                           GDBusObject        *object,
                           Session            *session)
{
  g_autoptr (GDBusInterface) interface = NULL;

  interface =
    g_dbus_object_get_interface (object,
                                 "org.freedesktop.RemoteDesktop1.Monitor");
  if (interface)
    monitor_removed (session, object);
}

Session *
session_new_fdo (MetaDBusFdoRemoteDesktop1Session *proxy)
{
  Session *session;
  GError *error = NULL;
  g_autofree char *keymap_control_path = NULL;
  g_autofree char *clipboard_path = NULL;

  session = g_object_new (TEST_TYPE_SESSION, NULL);
  session->type = REMOTE_DESKTOP_TYPE_FDO;
  session->remote_desktop1_session_proxy = proxy;
  session->seat_caps = g_array_new (FALSE, FALSE, sizeof (enum ei_device_capability));

  session->object_manager =
    meta_dbus_fdo_object_manager_client_new_for_bus_sync (
      G_BUS_TYPE_SESSION,
      G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_NONE,
      "org.freedesktop.RemoteDesktop1",
      g_dbus_proxy_get_object_path (G_DBUS_PROXY (proxy)),
      NULL,
      &error);
  if (!session->object_manager)
    g_error ("Failed to create object manager: %s", error->message);

  session->monitors = g_hash_table_new_full (g_str_hash, g_str_equal,
                                             g_free, (GDestroyNotify) monitor_free);
  g_signal_connect (session->object_manager, "object-added",
                    G_CALLBACK (on_session_object_added), session);
  g_signal_connect (session->object_manager, "object-removed",
                    G_CALLBACK (on_session_object_removed), session);

  if (!meta_dbus_fdo_remote_desktop1_session_call_enable_keymap_control_sync (
        proxy,
        &keymap_control_path,
        NULL,
        &error))
    g_error ("Failed to enable keymap control: %s", error->message);

  session->keymap_control_proxy =
    meta_dbus_fdo_remote_desktop1_keymap_control_proxy_new_for_bus_sync (
      G_BUS_TYPE_SESSION,
      G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
      "org.freedesktop.RemoteDesktop1",
      keymap_control_path,
      NULL, &error);
  if (!session->keymap_control_proxy)
    g_error ("Failed to acquire proxy: %s", error->message);

  if (!meta_dbus_fdo_remote_desktop1_session_call_enable_clipboard_sync (
        proxy,
        &clipboard_path,
        NULL,
        &error))
    g_error ("Failed to enable keymap control: %s", error->message);

  session->clipboard_proxy =
    meta_dbus_fdo_remote_desktop1_clipboard_proxy_new_for_bus_sync (
      G_BUS_TYPE_SESSION,
      G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
      "org.freedesktop.RemoteDesktop1",
      clipboard_path,
      NULL, &error);
  if (!session->clipboard_proxy)
    g_error ("Failed to acquire proxy: %s", error->message);

  g_signal_connect (session->clipboard_proxy,
                    "selection-owner-changed",
                    G_CALLBACK (on_selection_owner_changed_fdo),
                    session);
  g_signal_connect (session->clipboard_proxy,
                    "selection-transfer",
                    G_CALLBACK (on_selection_transfer_fdo),
                    session);

  return session;
}

Session *
screen_cast_create_session (RemoteDesktop *remote_desktop,
                            ScreenCast    *screen_cast)
{
  GVariantBuilder properties_builder;
  GError *error = NULL;
  g_autofree char *remote_desktop_session_path = NULL;
  MetaDBusRemoteDesktopSession *remote_desktop_session_proxy = NULL;
  g_autofree char *screen_cast_session_path = NULL;
  MetaDBusScreenCastSession *screen_cast_session_proxy;
  const char *session_id = NULL;
  Session *session;

  g_assert_cmpint (remote_desktop->type, ==, REMOTE_DESKTOP_TYPE_PRIVATE);

  if (remote_desktop)
    {
      if (!meta_dbus_remote_desktop_call_create_session_sync (
          META_DBUS_REMOTE_DESKTOP (remote_desktop->proxy),
          &remote_desktop_session_path,
          NULL,
          &error))
        g_error ("Failed to create session: %s", error->message);

      remote_desktop_session_proxy =
        meta_dbus_remote_desktop_session_proxy_new_for_bus_sync (
          G_BUS_TYPE_SESSION,
          G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
          "org.gnome.Mutter.RemoteDesktop",
          remote_desktop_session_path,
          NULL,
          &error);
      if (!remote_desktop_session_proxy)
        g_error ("Failed to acquire proxy: %s", error->message);

      session_id =
        meta_dbus_remote_desktop_session_get_session_id (
          remote_desktop_session_proxy);
    }

  g_variant_builder_init (&properties_builder, G_VARIANT_TYPE ("a{sv}"));

  if (session_id)
    {
      g_variant_builder_add (&properties_builder, "{sv}",
                             "remote-desktop-session-id",
                             g_variant_new_string (session_id));
    }

  if (!meta_dbus_screen_cast_call_create_session_sync (
        screen_cast->proxy,
        g_variant_builder_end (&properties_builder),
        &screen_cast_session_path,
        NULL,
        &error))
    g_error ("Failed to create session: %s", error->message);

  screen_cast_session_proxy =
    meta_dbus_screen_cast_session_proxy_new_for_bus_sync (
      G_BUS_TYPE_SESSION,
      G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
      "org.gnome.Mutter.ScreenCast",
      screen_cast_session_path,
      NULL,
      &error);
  if (!screen_cast_session_proxy)
    g_error ("Failed to acquire proxy: %s", error->message);

  session = session_new_private (remote_desktop_session_proxy,
                                 screen_cast_session_proxy);
  g_assert_nonnull (session);
  return session;
}

RemoteDesktop *
remote_desktop_new (RemoteDesktopType type)
{
  RemoteDesktop *remote_desktop;
  GError *error = NULL;

  remote_desktop = g_new0 (RemoteDesktop, 1);

  switch (type)
    {
    case REMOTE_DESKTOP_TYPE_PRIVATE:
      remote_desktop->proxy = G_DBUS_PROXY (meta_dbus_remote_desktop_proxy_new_for_bus_sync (
        G_BUS_TYPE_SESSION,
        G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
        "org.gnome.Mutter.RemoteDesktop",
        "/org/gnome/Mutter/RemoteDesktop",
        NULL,
        &error));
      if (!remote_desktop->proxy)
        g_error ("Failed to acquire proxy: %s", error->message);
      break;
    case REMOTE_DESKTOP_TYPE_FDO:
      remote_desktop->proxy = G_DBUS_PROXY (meta_dbus_fdo_remote_desktop1_proxy_new_for_bus_sync (
        G_BUS_TYPE_SESSION,
        G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
        "org.freedesktop.RemoteDesktop1",
        "/org/freedesktop/RemoteDesktop1",
        NULL,
        &error));
      if (!remote_desktop->proxy)
        g_error ("Failed to acquire proxy: %s", error->message);
      break;
    }

  remote_desktop->type = type;

  return remote_desktop;
}

void
remote_desktop_free (RemoteDesktop *remote_desktop)
{
  g_clear_object (&remote_desktop->proxy);
  g_free (remote_desktop);
}

static void
session_finalize (GObject *object)
{
  Session *session = TEST_SESSION (object);

  g_assert_null (session->ei);
  g_clear_pointer (&session->monitors, g_hash_table_unref);
  g_clear_object (&session->screen_cast_session_proxy);
  g_clear_object (&session->remote_desktop_session_proxy);
  g_clear_object (&session->remote_desktop1_session_proxy);
  g_clear_object (&session->object_manager);
  g_clear_pointer (&session->selection, g_hash_table_unref);
  g_clear_pointer (&session->mime_types, g_strfreev);

  G_OBJECT_CLASS (session_parent_class)->finalize (object);
}

static void
session_class_init (SessionClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = session_finalize;

  session_signals[SESSION_SELECTION_OWNER_CHANGED] =
    g_signal_new ("selection-owner-changed",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0,
                  NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
}

static void
session_init (Session *session)
{
  session->selection = g_hash_table_new_full (g_str_hash, g_str_equal,
                                              g_free, g_free);
}

Session *
remote_desktop_create_session (RemoteDesktop *remote_desktop)
{
  GError *error = NULL;
  g_autofree char *remote_desktop_session_path = NULL;
  MetaDBusFdoRemoteDesktop1Session *proxy = NULL;
  Session *session;
  GVariantBuilder options_builder;
  GVariantBuilder session_options_builder;

  g_assert_cmpint (remote_desktop->type, ==, REMOTE_DESKTOP_TYPE_FDO);

  g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_init (&session_options_builder, G_VARIANT_TYPE ("a{sv}"));

  if (!meta_dbus_fdo_remote_desktop1_call_create_session_sync (
      META_DBUS_FDO_REMOTE_DESKTOP1 (remote_desktop->proxy),
      g_variant_builder_end (&options_builder),
      g_variant_builder_end (&session_options_builder),
      &remote_desktop_session_path,
      NULL,
      &error))
    g_error ("Failed to create session: %s", error->message);

  proxy =
    meta_dbus_fdo_remote_desktop1_session_proxy_new_for_bus_sync (
      G_BUS_TYPE_SESSION,
      G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
      "org.freedesktop.RemoteDesktop1",
      remote_desktop_session_path,
      NULL,
      &error);
  if (!proxy)
    g_error ("Failed to acquire proxy: %s", error->message);

  session = session_new_fdo (proxy);
  g_assert_nonnull (session);
  return session;
}

ScreenCast *
screen_cast_new (void)
{
  ScreenCast *screen_cast;
  GError *error = NULL;

  screen_cast = g_new0 (ScreenCast, 1);
  screen_cast->proxy = meta_dbus_screen_cast_proxy_new_for_bus_sync (
    G_BUS_TYPE_SESSION,
    G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
    "org.gnome.Mutter.ScreenCast",
    "/org/gnome/Mutter/ScreenCast",
    NULL,
    &error);
  if (!screen_cast->proxy)
    g_error ("Failed to acquire proxy: %s", error->message);

  return screen_cast;
}

void
screen_cast_free (ScreenCast *screen_cast)
{
  g_clear_object (&screen_cast->proxy);
  g_free (screen_cast);
}

Monitor *
monitor_new (Session    *session,
             const char *path)
{
  Monitor *monitor;
  GError *error = NULL;

  monitor = g_new0 (Monitor, 1);
  monitor->session = session;
  monitor->proxy =
    meta_dbus_fdo_remote_desktop1_monitor_proxy_new_for_bus_sync (
      G_BUS_TYPE_SESSION,
      G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
      "org.freedesktop.RemoteDesktop1",
      path,
      NULL,
      &error);
  if (!monitor->proxy)
    g_error ("Failed to create monitor proxy: %s", error->message);

  return monitor;
}

void
monitor_free (Monitor *monitor)
{
  g_clear_object (&monitor->proxy);
  g_free (monitor);
}

Stream *
monitor_record_stream (Monitor    *monitor,
                       int         width,
                       int         height,
                       CursorMode  cursor_mode)
{
  GVariantBuilder options_builder;
  g_autofree char *id = NULL;
  g_autoptr (GVariant) info = NULL;
  GError *error = NULL;

  g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
  if (!meta_dbus_fdo_remote_desktop1_monitor_call_open_pipe_wire_stream_sync (
        monitor->proxy,
        g_variant_builder_end (&options_builder),
        &id,
        &info,
        NULL,
        &error))
    g_error ("Failed to open PipeWire stream: %s", error->message);

  return stream_new_fdo (monitor, id, width, height, cursor_mode, info);
}

void
monitor_remove (Monitor *monitor)
{
  GError *error = NULL;

  if (!meta_dbus_fdo_remote_desktop1_monitor_call_remove_sync (monitor->proxy,
                                                               NULL, &error))
    g_error ("Failed to remove virtual monitor: %s", error->message);
}

void
session_set_keymap (Session    *session,
                    const char *layouts,
                    const char *variants)
{
  struct xkb_context *xkb_context;
  struct xkb_rule_names names;
  struct xkb_keymap *xkb_keymap;
  g_autofree char *keymap_serialized = NULL;
  g_autofd int fd = -1;
  size_t keymap_size;
  void *keymap_mem;
  int fd_idx;
  GVariantBuilder options_builder;
  g_autoptr (GUnixFDList) fd_list = NULL;
  g_autoptr (GError) error = NULL;

  xkb_context = xkb_context_new (XKB_CONTEXT_NO_FLAGS);

  names.rules = "evdev";
  names.model = "pc105";
  names.layout = layouts;
  names.variant = variants;
  names.options = "";
  xkb_keymap = xkb_keymap_new_from_names (xkb_context, &names,
                                          XKB_KEYMAP_COMPILE_NO_FLAGS);
  g_assert_nonnull (xkb_keymap);

  keymap_serialized = xkb_keymap_get_as_string (xkb_keymap,
                                                XKB_KEYMAP_FORMAT_TEXT_V1);
  g_assert_nonnull (keymap_serialized);

  fd = memfd_create ("mdk-keymap", MFD_ALLOW_SEALING | MFD_CLOEXEC);
  g_assert_cmpint (fd, >=, 0);

  keymap_size = strlen (keymap_serialized) + 1;
  if (ftruncate (fd, keymap_size) == -1)
    g_error ("ftruncate of keymap fd failed: %s", g_strerror (errno));

  keymap_mem = mmap (NULL, keymap_size, PROT_WRITE, MAP_SHARED, fd, 0);
  g_assert_true (keymap_mem != MAP_FAILED);
  strcpy (keymap_mem, keymap_serialized);
  g_assert_cmpint (munmap (keymap_mem, keymap_size), !=, -1);

  fd_list = g_unix_fd_list_new ();
  fd_idx = g_unix_fd_list_append (fd_list, fd, &error);
  g_assert_no_error (error);

  g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&options_builder, "{sv}",
                         "keymap-type",
                         g_variant_new_uint32 (KEYMAP_TYPE_XKB));
  g_variant_builder_add (&options_builder, "{sv}",
                         "xkb-keymap-format",
                         g_variant_new_uint32 (XKB_KEYMAP_FORMAT_XKB_TEXT_V1));
  g_variant_builder_add (&options_builder, "{sv}",
                         "xkb-keymap",
                         g_variant_new_handle (fd_idx));
  g_variant_builder_add (&options_builder, "{sv}",
                         "xkb-keymap-layout-index",
                         g_variant_new_uint32 (0));
  g_variant_builder_add (&options_builder, "{sv}",
                         "lock-keymap",
                         g_variant_new_boolean (TRUE));

  switch (session->type)
    {
    case REMOTE_DESKTOP_TYPE_PRIVATE:
      meta_dbus_remote_desktop_session_call_set_keymap_sync (
        session->remote_desktop_session_proxy,
        g_variant_builder_end (&options_builder),
        fd_list, NULL,
        NULL, &error);
      break;
    case REMOTE_DESKTOP_TYPE_FDO:
      meta_dbus_fdo_remote_desktop1_keymap_control_call_set_keymap_sync (
        session->keymap_control_proxy,
        g_variant_builder_end (&options_builder),
        fd_list, NULL,
        NULL, &error);
      break;
    }
  g_assert_no_error (error);
}

void
session_set_keymap_layout_index (Session            *session,
                                 xkb_layout_index_t  layout_index)
{
  g_autoptr (GError) error = NULL;

  switch (session->type)
    {
    case REMOTE_DESKTOP_TYPE_PRIVATE:
      meta_dbus_remote_desktop_session_call_set_keymap_layout_index_sync (
        session->remote_desktop_session_proxy,
        layout_index,
        NULL, &error);
      break;
    case REMOTE_DESKTOP_TYPE_FDO:
      meta_dbus_fdo_remote_desktop1_keymap_control_call_set_keymap_layout_index_sync (
        session->keymap_control_proxy,
        layout_index,
        NULL, &error);
      break;
    }
  g_assert_no_error (error);
}

static void
on_selection_transfer_private (MetaDBusRemoteDesktopSession *proxy,
                               const char                   *mime_type,
                               uint32_t                      serial,
                               Session                      *session)
{
  GError *error = NULL;
  g_autoptr (GVariant) fd_variant = NULL;
  g_autoptr (GUnixFDList) fd_list = NULL;
  int fd_idx = -1;
  g_autofd int fd = -1;
  g_autoptr (GOutputStream) output_stream = NULL;
  const char *value;

  meta_dbus_remote_desktop_session_call_selection_write_sync (
    proxy,
    serial,
    NULL,
    &fd_variant,
    &fd_list,
    NULL, &error);
  g_assert_no_error (error);

  g_variant_get (fd_variant, "h", &fd_idx);
  g_assert_cmpint (fd_idx, <, g_unix_fd_list_get_length (fd_list));
  g_assert_cmpint (fd_idx, >=, 0);

  fd = g_unix_fd_list_get (fd_list, fd_idx, &error);
  g_assert_no_error (error);

  value = g_hash_table_lookup (session->selection, mime_type);
  g_assert_nonnull (value);

  output_stream = g_unix_output_stream_new (g_steal_fd (&fd), TRUE);
  g_output_stream_write_all (output_stream,
                             value,
                             strlen (value) + 1,
                             NULL, NULL, &error);
  g_assert_no_error (error);
}

static void
on_selection_transfer_fdo (MetaDBusFdoRemoteDesktop1Clipboard *proxy,
                           const char                         *mime_type,
                           uint32_t                            serial,
                           GVariant                           *options,
                           Session                            *session)
{
  GVariantBuilder options_builder;
  GError *error = NULL;
  g_autoptr (GVariant) fd_variant = NULL;
  g_autoptr (GUnixFDList) fd_list = NULL;
  int fd_idx = -1;
  g_autofd int fd = -1;
  g_autoptr (GOutputStream) output_stream = NULL;
  const char *value;

  g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
  meta_dbus_fdo_remote_desktop1_clipboard_call_selection_write_sync (
    proxy,
    serial,
    g_variant_builder_end (&options_builder),
    NULL,
    &fd_variant,
    &fd_list,
    NULL, &error);
  g_assert_no_error (error);

  g_variant_get (fd_variant, "h", &fd_idx);
  g_assert_cmpint (fd_idx, <, g_unix_fd_list_get_length (fd_list));
  g_assert_cmpint (fd_idx, >=, 0);

  fd = g_unix_fd_list_get (fd_list, fd_idx, &error);
  g_assert_no_error (error);

  value = g_hash_table_lookup (session->selection, mime_type);
  g_assert_nonnull (value);

  output_stream = g_unix_output_stream_new (g_steal_fd (&fd), TRUE);
  g_output_stream_write_all (output_stream,
                             value,
                             strlen (value) + 1,
                             NULL, NULL, &error);
  g_assert_no_error (error);
}

static GVariant *
create_clipboard_options (GHashTable *selection)
{
  GVariantBuilder builder;
  GHashTableIter iter;
  char *mime_type;

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sv}"));

  g_variant_builder_open (&builder, G_VARIANT_TYPE ("{sv}"));
  g_variant_builder_add (&builder, "s", "mime-types");
  g_variant_builder_open (&builder, G_VARIANT_TYPE ("v"));
  g_variant_builder_open (&builder, G_VARIANT_TYPE ("as"));

  g_hash_table_iter_init (&iter, selection);
  while (g_hash_table_iter_next (&iter, (gpointer *) &mime_type, NULL))
    g_variant_builder_add (&builder, "s", mime_type);

  g_variant_builder_close (&builder);
  g_variant_builder_close (&builder);
  g_variant_builder_close (&builder);

  return g_variant_builder_end (&builder);
}

void
session_set_selection (Session *session,
                       ...)
{
  va_list va_args;
  char *mime_type;
  GError *error = NULL;

  g_hash_table_remove_all (session->selection);

  va_start (va_args, session);
  while ((mime_type = va_arg (va_args, char *)))
    {
      char *value = va_arg (va_args, char *);

      g_hash_table_insert (session->selection,
                           g_strdup (mime_type),
                           g_strdup (value));
    }
  va_end (va_args);

  switch (session->type)
    {
    case REMOTE_DESKTOP_TYPE_PRIVATE:
      meta_dbus_remote_desktop_session_call_set_selection_sync (
        session->remote_desktop_session_proxy,
        create_clipboard_options (session->selection),
        NULL, &error);
      break;
    case REMOTE_DESKTOP_TYPE_FDO:
      meta_dbus_fdo_remote_desktop1_clipboard_call_set_selection_sync (
        session->clipboard_proxy,
        create_clipboard_options (session->selection),
        NULL, &error);
      break;
    }
  g_assert_no_error (error);
}

static void
notify_selection_owner_changed (Session *session,
                                GStrv    mime_types)
{
  if (mime_types)
    {
      g_hash_table_remove_all (session->selection);
      session->mime_types = g_steal_pointer (&mime_types);
    }
  else
    {
      g_clear_pointer (&session->mime_types, g_strfreev);
    }

  g_signal_emit (session, session_signals[SESSION_SELECTION_OWNER_CHANGED], 0);
}

static void
on_selection_owner_changed_private (MetaDBusRemoteDesktopSession *proxy,
                                    GVariant                     *options,
                                    Session                      *session)
{
  g_auto (GStrv) mime_types = NULL;
  gboolean is_owner = FALSE;

  g_variant_lookup (options, "mime-types", "(^as)", &mime_types);
  g_variant_lookup (options, "session-is-owner", "b", &is_owner);

  if (is_owner)
    notify_selection_owner_changed (session, NULL);
  else
    notify_selection_owner_changed (session, g_steal_pointer (&mime_types));
}

static void
on_selection_owner_changed_fdo (MetaDBusFdoRemoteDesktop1Clipboard *proxy,
                                GVariant                           *options,
                                Session                            *session)
{
  g_auto (GStrv) mime_types = NULL;
  gboolean is_owner = FALSE;

  g_variant_lookup (options, "mime-types", "^as", &mime_types);
  g_variant_lookup (options, "session-is-owner", "b", &is_owner);

  if (is_owner)
    notify_selection_owner_changed (session, NULL);
  else
    notify_selection_owner_changed (session, g_steal_pointer (&mime_types));
}

static void
read_bytes_cb (GObject      *source_object,
               GAsyncResult *result,
               gpointer      user_data)
{
  GInputStream *input_stream = G_INPUT_STREAM (source_object);
  GBytes **bytes = user_data;
  GError *error = NULL;

  *bytes = g_input_stream_read_bytes_finish (input_stream, result, &error);
  g_assert_no_error (error);
}

char *
session_read_selection (Session    *session,
                        const char *mime_type)
{
  GError *error = NULL;
  g_autoptr (GVariant) fd_variant = NULL;
  g_autoptr (GUnixFDList) fd_list = NULL;
  int fd_idx = -1;
  g_autofd int fd = -1;
  g_autoptr (GInputStream) input_stream = NULL;
  GBytes *bytes = NULL;
  GVariantBuilder options_builder;
  size_t size;

  g_assert_nonnull (session->mime_types);
  g_assert_true (g_strv_contains ((const char * const *) session->mime_types,
                                  mime_type));

  switch (session->type)
    {
    case REMOTE_DESKTOP_TYPE_PRIVATE:
      meta_dbus_remote_desktop_session_call_selection_read_sync (
        session->remote_desktop_session_proxy,
        mime_type,
        NULL,
        &fd_variant,
        &fd_list,
        NULL, &error);
      break;
    case REMOTE_DESKTOP_TYPE_FDO:
      g_variant_builder_init (&options_builder, G_VARIANT_TYPE ("a{sv}"));
      meta_dbus_fdo_remote_desktop1_clipboard_call_selection_read_sync (
        session->clipboard_proxy,
        mime_type,
        g_variant_builder_end (&options_builder),
        NULL,
        &fd_variant,
        &fd_list,
        NULL, &error);
      break;
    }

  g_assert_no_error (error);

  g_variant_get (fd_variant, "h", &fd_idx);
  g_assert_cmpint (fd_idx, <, g_unix_fd_list_get_length (fd_list));
  g_assert_cmpint (fd_idx, >=, 0);

  fd = g_unix_fd_list_get (fd_list, fd_idx, &error);
  g_assert_no_error (error);

  if (session->selection_closes)
    return NULL;

  input_stream = g_unix_input_stream_new (g_steal_fd (&fd), TRUE);
  g_input_stream_read_bytes_async (input_stream, 8192, G_PRIORITY_DEFAULT,
                                   NULL, read_bytes_cb, &bytes);
  while (!bytes)
    g_main_context_iteration (NULL, TRUE);

  return g_bytes_unref_to_data (bytes, &size);
}

void
session_set_selection_read_closes (Session  *session,
                                   gboolean  closes)
{
  session->selection_closes = closes;
}
