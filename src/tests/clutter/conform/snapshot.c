#define CLUTTER_DISABLE_DEPRECATION_WARNINGS
#include <clutter/clutter.h>

#include "tests/clutter-test-utils.h"

static ClutterColorState *
get_default_color_state (void)
{
  ClutterContext *context = clutter_test_get_context ();
  ClutterColorManager *color_manager =
    clutter_context_get_color_manager (context);
  ClutterColorState *color_state =
    clutter_color_manager_get_default_color_state (color_manager);

  return color_state;
}

static ClutterPaintContext *
create_offscreen_paint_context (int width,
                                int height)
{
  g_autoptr (ClutterPaintContext) paint_context = NULL;
  g_autoptr (CoglOffscreen) offscreen = NULL;
  g_autoptr (CoglTexture) bitmap_texture = NULL;
  g_autoptr (GError) error = NULL;
  ClutterBackend *clutter_backend;
  CoglContext *cogl_context;

  clutter_backend = clutter_get_default_backend ();
  g_assert_nonnull (clutter_backend);

  cogl_context = clutter_backend_get_cogl_context (clutter_backend);
  g_assert_nonnull (cogl_context);

  bitmap_texture = cogl_texture_2d_new_with_size (cogl_context, width, height);
  cogl_texture_allocate (COGL_TEXTURE (bitmap_texture), &error);
  g_assert_no_error (error);

  offscreen = cogl_offscreen_new_with_texture (COGL_TEXTURE (bitmap_texture));
  cogl_framebuffer_allocate (COGL_FRAMEBUFFER (offscreen), &error);
  g_assert_no_error (error);

  paint_context =
    clutter_paint_context_new_for_framebuffer (COGL_FRAMEBUFFER (offscreen),
                                               NULL,
                                               CLUTTER_PAINT_FLAG_CLEAR,
                                               get_default_color_state ());
  g_assert_nonnull (paint_context);

  return g_steal_pointer (&paint_context);
}

static void
snapshot_new (void)
{
  g_autoptr (ClutterPaintContext) paint_context = NULL;
  g_autoptr (ClutterSnapshot) snapshot = NULL;

  paint_context = create_offscreen_paint_context (800, 600);
  snapshot = clutter_snapshot_new (paint_context,
                                   get_default_color_state ());
  g_assert_nonnull (snapshot);
}

CLUTTER_TEST_SUITE (
  CLUTTER_TEST_UNIT ("/snapshot/new", snapshot_new)
)
