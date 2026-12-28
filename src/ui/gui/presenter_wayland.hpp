/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"

#include <gtk/gtk.h>
#include <memory>

namespace dt
{
// shows a frame in linear light on a tagged surface below GTK's own, seen
// through a hole of the image's coverage. everything GTK draws above the
// image and all input stay with GTK.
class wayland_layer
{
public:
  // GTK 4.24 leaves its own surfaces untagged on KWin 6.8 even with
  // GDK_DEBUG=color-mgmt. gdk_wayland_color_prepare requires sRGB transfer
  static bool supported (GdkDisplay *display);
  explicit wayland_layer (GtkWidget *canvas);
  ~wayland_layer ();
  wayland_layer (const wayland_layer &) = delete;

  // called from the canvas's snapshot. false draws nothing: the caller has
  // to show the texture itself, as while the first description is pending
  bool draw (GtkSnapshot *snapshot, GdkTexture *texture,
             const render_frame &frame, const graphene_rect_t &target,
             pixel_point origin, double zoom);
  void hide ();

private:
  struct state;
  std::unique_ptr<state> data;
};
}
