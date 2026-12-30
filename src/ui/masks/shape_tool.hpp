/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/masks/brush.h"
#include "ui/gui/presenter.hpp"

namespace dt::masks
{
struct coordinates
{
  edit_projection stage;
  canvas_transform screen;
  mask_point normalize (pixel_point p) const;
  pixel_point project (mask_point p) const;
};

enum class grip
{
  body,
  node,
  inward,
  outward,
  border,
  horizontal,
  vertical,
  rotate,
  segment
};
struct handle
{
  grip part;
  std::size_t index = 0;
};

std::optional<handle> locate (const drawn_shape &shape,
                              const coordinates &view, pixel_point cursor);
void include_handles (canvas_limits &limits, const drawn_shape &shape,
                      const edit_projection &stage, pixel_rect shown);
void paint_brush (cairo_t *cr, const stroke &line, const coordinates &view);
void paint_handles (cairo_t *cr, const drawn_shape &shape,
                    const coordinates &view,
                    std::optional<pixel_point> cursor);
double path_size (const stroke &path);
void scale_path (stroke &s, float factor);
bool erase (stroke &s, handle hit);
handle insert (stroke &s, std::size_t segment, mask_point p);
handle press (drawn_shape &shape, handle hit, mask_point at,
              GdkModifierType mods);
void toggle_border (ellipse &e);
void turn (drawn_shape &shape, pixel_rect domain, double angle);
void drag (drawn_shape &shape, handle hit, pixel_rect domain, mask_point start,
           mask_point end, GdkModifierType mods);
void softness (drawn_shape &shape, float factor);
}
