/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"
#include "ui/gui/desktop/input.h"

namespace dt::camera
{
struct live_view
{
  using surface = std::shared_ptr<GdkTexture>;
  surface image, reference;
  unsigned rotation = 0, side = 0, mode = 0, guide = 0;
  bool mirror = false, split = false, zoom = false;
  double divide = .5, opacity = 1;

  void show (const render_frame &frame);
  void compare (const render_frame &frame);
  void paint (GtkSnapshot *snapshot, int width, int height, int scale,
              bool live);
  void drag (drag_phase phase, pointer_sample p);
  void rotate_split ();
  static std::vector<const char *> operators ();

private:
  double origin = 0, span = 1, other_origin = 0, other_span = 1;
  double cross = .5, start = .5, other_start = .5;
  bool dividing = false;
};
}
