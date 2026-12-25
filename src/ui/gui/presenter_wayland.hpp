/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"

#include <functional>
#include <gtk/gtk.h>
#include <memory>

namespace dt
{
// the compositor converts tagged surfaces to each monitor. GTK 4.24 leaves
// its own surfaces untagged: wp_color_management_v1 is off by default, and
// with GDK_DEBUG=color-mgmt it insists on the srgb transfer function, which
// KWin 6.8 no longer offers (gdkwaylandcolor.c, gdk_wayland_color_prepare()).
bool color_managed (GdkDisplay *display);

// peak over reference white of the monitor a mapped surface is on
class wayland_headroom
{
public:
  wayland_headroom (GdkSurface *surface, std::function<void (double)> report);
  ~wayland_headroom ();
  wayland_headroom (const wayland_headroom &) = delete;

private:
  struct state;
  std::unique_ptr<state> data;
};

// shows a frame in linear light on a tagged surface below GTK's own, seen
// through a hole of the image's coverage. everything GTK draws above the
// image and all input stay with GTK.
class wayland_layer
{
public:
  // for a mapped canvas on a color_managed() display
  explicit wayland_layer (GtkWidget *canvas);
  ~wayland_layer ();
  wayland_layer (const wayland_layer &) = delete;

  // called from the canvas's snapshot. false draws nothing: the caller has
  // to show the texture itself, as while the first description is pending
  bool draw (GtkSnapshot *snapshot, GdkTexture *texture,
             const render_frame &frame, const graphene_rect_t &target);
  void hide ();

private:
  struct state;
  std::unique_ptr<state> data;
};
}
