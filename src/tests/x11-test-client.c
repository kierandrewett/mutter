/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */
/*
 * Copyright (C) 2022 Alan Jenkins.
 * Copyright (C) 2023 Canonical Ltd.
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

#include <stdio.h>
#include <string.h>

#include <glib.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/Xmd.h>

static const char *event_names[] =
{
  [KeyPress] = "KeyPress",
  [KeyRelease] = "KeyRelease",
  [ButtonPress] = "ButtonPress",
  [ButtonRelease] = "ButtonRelease",
  [MotionNotify] = "MotionNotify",
  [EnterNotify] = "EnterNotify",
  [LeaveNotify] = "LeaveNotify",
  [FocusIn] = "FocusIn",
  [FocusOut] = "FocusOut",
  [KeymapNotify] = "KeymapNotify",
  [Expose] = "Expose",
  [GraphicsExpose] = "GraphicsExpose",
  [NoExpose] = "NoExpose",
  [VisibilityNotify] = "VisibilityNotify",
  [CreateNotify] = "CreateNotify",
  [DestroyNotify] = "DestroyNotify",
  [UnmapNotify] = "UnmapNotify",
  [MapNotify] = "MapNotify",
  [MapRequest] = "MapRequest",
  [ReparentNotify] = "ReparentNotify",
  [ConfigureNotify] = "ConfigureNotify",
  [ConfigureRequest] = "ConfigureRequest",
  [GravityNotify] = "GravityNotify",
  [ResizeRequest] = "ResizeRequest",
  [CirculateNotify] = "CirculateNotify",
  [CirculateRequest] = "CirculateRequest",
  [PropertyNotify] = "PropertyNotify",
  [SelectionClear] = "SelectionClear",
  [SelectionRequest] = "SelectionRequest",
  [SelectionNotify] = "SelectionNotify",
  [ColormapNotify] = "ColormapNotify",
  [ClientMessage] = "ClientMessage",
  [MappingNotify] = "MappingNotify",
  [GenericEvent] = "GenericEvent",
};

static Atom atom__NET_WM_ALLOWED_ACTIONS;
static Atom atom__GTK_EDGE_CONSTRAINTS;
static Atom atom__MUTTER_NEEDS_FRAME;
static Atom atom__NET_FRAME_EXTENTS;
static Atom atom__NET_WM_DESKTOP;
static Atom atom__NET_WM_STATE;
static Atom atom__XWAYLAND_ALLOW_COMMITS;
static Atom ignore_properties[16];
static gboolean is_x11;

static gboolean
should_ignore_event (XEvent *xev)
{
  Atom *ignore;

  if (xev->type != PropertyNotify)
    return FALSE;

  for (ignore = ignore_properties; *ignore; ignore++)
    if (*ignore == xev->xproperty.atom)
      return TRUE;

  return FALSE;
}

static void
wait_event (Display *dpy, XEvent *xev)
{
  do
  {
    xev->type = 0;
    if (!XCheckMaskEvent (dpy, -1, xev))
      {
        GPollFD pfd;
        pfd.fd = ConnectionNumber (dpy);
        pfd.events = G_IO_IN;
        if (g_poll (&pfd, 1, 200) <= 0) return;
        XNextEvent (dpy, xev);
      }
  } while (should_ignore_event (xev));

  if (xev->type == PropertyNotify)
    g_message ("%s on %#lx for %s (%s)", event_names[xev->type], xev->xany.window,
               XGetAtomName (dpy, xev->xproperty.atom),
               xev->xproperty.state ? "PropertyDelete" : "PropertyNewValue");
  else
    g_message ("%s on %#lx", event_names[xev->type], xev->xany.window);
}

static Window
get__NET_ACTIVE_WINDOW (Display *dpy)
{
  unsigned long count, remaining;
  Window window = None, *value;
  Atom atom, type;
  int format;

  atom = XInternAtom (dpy, "_NET_ACTIVE_WINDOW", False);

  if (!XGetWindowProperty (dpy, DefaultRootWindow (dpy), atom, 0, 65536 / sizeof(Window), False, XA_WINDOW,
                           &type, &format, &count, &remaining, (unsigned char **)&value))
    {
      if (type == XA_WINDOW && format == 32) window = *value;
      XFree( value );
    }

  g_message ("_NET_ACTIVE_WINDOW %#lx", window);
  return window;
}

static int
get_WM_STATE (Display *dpy, Window win)
{
  unsigned long count, remaining;
  int format, ret = -1;
  Atom atom, type;
  struct
  {
    CARD32 state;
    XID    icon;
  } *state;

  atom = XInternAtom (dpy, "WM_STATE", False);

  if (!XGetWindowProperty (dpy, win, atom, 0, sizeof(*state) / sizeof(CARD32), False, atom,
                           &type, &format, &count, &remaining, (unsigned char **)&state))
    {
      if (type == atom) ret = state->state;
      XFree( state );
    }

  g_message ("%#lx WM_STATE %d", win, ret);
  return ret;
}

#define assert_event(d, t) \
  G_STMT_START { \
    XEvent xev; \
    wait_event ((d), &xev); \
    g_assert_cmpint (xev.type, ==, (t)); \
  } G_STMT_END

#define assert_property(d, n, s) \
  G_STMT_START { \
    XEvent xev; \
    wait_event ((d), &xev); \
    g_assert_cmpint (xev.type, ==, PropertyNotify); \
    const char *name = XGetAtomName ((d), xev.xproperty.atom); \
    g_assert (!strcmp ((n), name) || !fprintf (stderr, "%s:%d name %s\n", __FILE__, __LINE__, name)); \
    g_assert (xev.xproperty.state == (s) || !fprintf (stderr, "%s:%d state %d\n", __FILE__, __LINE__, xev.xproperty.state)); \
  } G_STMT_END

#define assert_WM_STATE(d, w, s) \
  G_STMT_START { \
    int state = get_WM_STATE ((d), (w)); \
    g_assert_cmpint (state, ==, (s)); \
  } G_STMT_END

#define assert__NET_ACTIVE_WINDOW(d, w) \
  G_STMT_START { \
    Window cur = get__NET_ACTIVE_WINDOW ((d)); \
    g_assert_cmpint (cur, ==, (w)); \
  } G_STMT_END

#define flush_events(d) \
  G_STMT_START { \
    XEvent xev; \
    g_message ("Flushing events"); \
    do wait_event ((d), &xev); while (xev.type); \
    g_message ("done"); \
  } G_STMT_END

static Window
create_test_window (Display *dpy, unsigned long mask, XSetWindowAttributes *attrs)
{
  Window win = XCreateWindow (dpy,
                              DefaultRootWindow (dpy),
                              100, 100, 100, 100,
                              0,
                              CopyFromParent,
                              CopyFromParent,
                              CopyFromParent,
                              mask,
                              attrs);
  g_message ("Created window %#lx", win);
  return win;
}

static void
test_managed (Display *dpy, gboolean first)
{
  XSetWindowAttributes attrs;
  Window win;

  ignore_properties[0] = atom__NET_WM_ALLOWED_ACTIONS;
  ignore_properties[1] = atom__GTK_EDGE_CONSTRAINTS;
  ignore_properties[2] = atom__MUTTER_NEEDS_FRAME;
  ignore_properties[3] = atom__NET_FRAME_EXTENTS;
  ignore_properties[4] = atom__NET_WM_DESKTOP;
  ignore_properties[5] = atom__NET_WM_STATE;
  ignore_properties[6] = atom__XWAYLAND_ALLOW_COMMITS;
  ignore_properties[7] = 0;

  attrs.event_mask = StructureNotifyMask | PropertyChangeMask;
  win = create_test_window (dpy, CWEventMask, &attrs);

  g_message ("Mapping %#lx", win);
  XMapWindow (dpy, win);
  assert_property (dpy, "WM_STATE", PropertyNewValue);
  assert_WM_STATE (dpy, win, NormalState);
  if (first && is_x11)
    {
      assert_event (dpy, ConfigureNotify);
      assert_event (dpy, ConfigureNotify);
      assert_property (dpy, "WM_STATE", PropertyNewValue);
      assert_WM_STATE (dpy, win, IconicState);
    }
  assert_event (dpy, ReparentNotify);
  assert_event (dpy, ConfigureNotify);
  assert_event (dpy, MapNotify);
  if (!first && is_x11)
    assert_event (dpy, ConfigureNotify);
  if (first && is_x11)
    {
      assert_property (dpy, "WM_STATE", PropertyNewValue);
      assert_WM_STATE (dpy, win, NormalState);
    }
  assert_event (dpy, 0);


  g_message ("Unmapping %#lx", win);
  XWithdrawWindow (dpy, win, XDefaultScreen (dpy));
  assert_event (dpy, UnmapNotify);
  assert_property (dpy, "WM_STATE", PropertyNewValue);
  assert_WM_STATE (dpy, win, WithdrawnState);
  assert_event (dpy, ConfigureNotify);
  assert_event (dpy, ReparentNotify);
  assert_event (dpy, 0);

  g_message ("Destroying %#lx", win);
  XDestroyWindow (dpy, win);
  assert_event (dpy, DestroyNotify);
  assert_property (dpy, "WM_STATE", PropertyDelete);
  assert_event (dpy, 0);
}

static void
test_motif_wm_hints (Display *dpy)
{
  struct MotifWmHints
  {
    unsigned long flags;
    unsigned long functions;
    unsigned long decorations;
    long input_mode;
    unsigned long status;
  };
  struct MotifWmHints hints;

  Atom atom = XInternAtom (dpy, "_MOTIF_WM_HINTS", False);
  XSetWindowAttributes attrs;
  Window win, active = None;

  ignore_properties[0] = atom__NET_WM_ALLOWED_ACTIONS;
  ignore_properties[1] = atom__GTK_EDGE_CONSTRAINTS;
  ignore_properties[2] = atom__MUTTER_NEEDS_FRAME;
  ignore_properties[3] = atom__NET_FRAME_EXTENTS;
  ignore_properties[4] = atom__NET_WM_DESKTOP;
  ignore_properties[5] = atom__NET_WM_STATE;
  ignore_properties[6] = atom__XWAYLAND_ALLOW_COMMITS;
  ignore_properties[7] = 0;

  attrs.event_mask = StructureNotifyMask | PropertyChangeMask | FocusChangeMask;
  win = XCreateWindow (dpy,
                       DefaultRootWindow (dpy),
                       100, 100, 100, 100,
                       0,
                       CopyFromParent,
                       CopyFromParent,
                       CopyFromParent,
                       CWEventMask,
                       &attrs);


  XMapWindow (dpy, win);
  assert_property (dpy, "WM_STATE", PropertyNewValue);
  assert_WM_STATE (dpy, win, NormalState);
  assert_event (dpy, ReparentNotify);
  assert_event (dpy, ConfigureNotify);
  assert_event (dpy, MapNotify);
  if (is_x11) assert_event (dpy, ConfigureNotify);
  assert_event (dpy, FocusIn);
  assert_event (dpy, 0);

  XWindowAttributes attribs;
  XGetWindowAttributes (dpy, win, &attribs);
  g_assert (attribs.map_state == IsViewable);

  hints.flags = 2; /* decorations */

  g_message ("Removing %#lx decorations", win);
  hints.decorations = 0;
  XChangeProperty (dpy, win, atom, atom, 32, PropModeReplace, (unsigned char *)&hints, sizeof(hints) / sizeof(long) );
  assert_property (dpy, "_MOTIF_WM_HINTS", PropertyNewValue);
  assert_event (dpy, UnmapNotify);
  assert_event (dpy, FocusOut);
  assert_event (dpy, ReparentNotify);
  assert_event (dpy, MapNotify);
  assert_event (dpy, FocusIn);
  assert_event (dpy, ConfigureNotify);
  assert_event (dpy, 0);

  XGetWindowAttributes (dpy, win, &attribs);
  g_assert (attribs.map_state == IsViewable);
  assert__NET_ACTIVE_WINDOW (dpy, win);

  g_message ("Restoring %#lx decorations", win);
  hints.decorations = 1; /* all */
  XChangeProperty (dpy, win, atom, atom, 32, PropModeReplace, (unsigned char *)&hints, sizeof(hints) / sizeof(long) );
  assert_property (dpy, "_MOTIF_WM_HINTS", PropertyNewValue);
  if (!getenv ("MUTTER_SYNC") && is_x11)
    {
      assert_property (dpy, "WM_STATE", PropertyNewValue);
      assert_WM_STATE (dpy, win, IconicState);
      assert_event (dpy, FocusOut);
      assert_event (dpy, UnmapNotify);
      assert_event (dpy, ConfigureNotify);
      assert_event (dpy, ReparentNotify);
      assert_event (dpy, ConfigureNotify);
      assert_event (dpy, MapNotify);
      assert_property (dpy, "WM_STATE", PropertyNewValue);
      assert_WM_STATE (dpy, win, NormalState);
    }
  else
    {
      assert_event (dpy, UnmapNotify);
      assert_event (dpy, FocusOut);
      assert_event (dpy, ReparentNotify);
      assert_event (dpy, MapNotify);
      assert_event (dpy, ConfigureNotify);
      assert_event (dpy, FocusIn);
    }
  assert_event (dpy, 0);

  XGetWindowAttributes (dpy, win, &attribs);
  g_assert (attribs.map_state == IsViewable);
  if (!getenv ("MUTTER_SYNC") && is_x11)
    assert__NET_ACTIVE_WINDOW (dpy, None);
  else
    assert__NET_ACTIVE_WINDOW (dpy, win);

  /* test switching decorations on / off rapidly */
  for (int i = 0; i < 10; i++)
    {
      XEvent event;
      hints.decorations = !hints.decorations;
      XChangeProperty (dpy, win, atom, atom, 32, PropModeReplace, (unsigned char *)&hints, sizeof(hints) / sizeof(long) );
      wait_event (dpy, &event);
    }
  flush_events (dpy);

  XGetWindowAttributes (dpy, win, &attribs);
  g_assert (attribs.map_state == IsViewable);
  if (!getenv ("MUTTER_SYNC") && is_x11)
    assert__NET_ACTIVE_WINDOW (dpy, None);
  else
  {
    /* result is flaky with MUTTER_SYNC=1 */
    active = get__NET_ACTIVE_WINDOW (dpy);
    assert__NET_ACTIVE_WINDOW (dpy, active);
  }

  g_message ("Unmapping %#lx window", win);
  XWithdrawWindow (dpy, win, XDefaultScreen (dpy));
  assert_event (dpy, UnmapNotify);
  if (active == win)
    assert_event (dpy, FocusOut);
  assert_property (dpy, "WM_STATE", PropertyNewValue);
  assert_WM_STATE (dpy, win, WithdrawnState);
  assert_event (dpy, ConfigureNotify);
  assert_event (dpy, ReparentNotify);
  assert_event (dpy, 0);

  XDestroyWindow (dpy, win);
  assert_event (dpy, DestroyNotify);
  assert_property (dpy, "_MOTIF_WM_HINTS", PropertyDelete);
  assert_property (dpy, "WM_STATE", PropertyDelete);
  assert_event (dpy, 0);
}

int
main (int argc, char **argv)
{
  Display *dpy = XOpenDisplay ("");
  int major, event, error;

  atom__NET_WM_ALLOWED_ACTIONS = XInternAtom (dpy, "_NET_WM_ALLOWED_ACTIONS", TRUE);
  atom__GTK_EDGE_CONSTRAINTS = XInternAtom (dpy, "_GTK_EDGE_CONSTRAINTS", TRUE);
  atom__MUTTER_NEEDS_FRAME = XInternAtom (dpy, "_MUTTER_NEEDS_FRAME", TRUE);
  atom__NET_FRAME_EXTENTS = XInternAtom (dpy, "_NET_FRAME_EXTENTS", TRUE);
  atom__NET_WM_DESKTOP = XInternAtom (dpy, "_NET_WM_DESKTOP", TRUE);
  atom__NET_WM_STATE = XInternAtom (dpy, "_NET_WM_STATE", TRUE);
  atom__XWAYLAND_ALLOW_COMMITS = XInternAtom (dpy, "_XWAYLAND_ALLOW_COMMITS", TRUE);
  is_x11 = !XQueryExtension (dpy, "XWAYLAND", &major, &event, &error);

  test_managed (dpy, TRUE);
  test_managed (dpy, FALSE);
  test_motif_wm_hints (dpy);

  XCloseDisplay (dpy);
  return 0;
}
