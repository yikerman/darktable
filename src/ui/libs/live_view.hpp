/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/input.h"

namespace dt::camera
{
struct live_view
{
  using surface = std::shared_ptr<GdkTexture>;
  surface image, reference;
  std::optional<scope_counts> histogram;
  unsigned rotation = 0, side = 0, mode = 0, guide = 0;
  bool mirror = false, split = false, zoom = false;
  double divide = .5, opacity = 1, dx = 0, dy = 0;

  void show (const render_frame &frame);
  void compare (const render_frame &frame);
  void paint (GtkSnapshot *snapshot, int width, int height, int scale);
  void scope (const paint_context &ctx) const;
  void drag (drag_phase phase, pointer_sample p);
  void reset_zoom ();
  static std::vector<const char *> operators ();

private:
  double origin = 0, span = 1, start = .5, pan_x = 0, pan_y = 0;
  pointer_sample press{};
  bool dividing = false;
};
}
