/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
enum class retouch_drawing
{
  circle,
  ellipse,
  path,
  brush
};

// what a new shape gets. all lengths are fractions of the short side
struct retouch_template
{
  retouch_drawing kind = retouch_drawing::circle;
  float radius = .02f, border = .02f, hardness = .5f;
  operation_record values;            // everything but the shape
  std::optional<mask_point> source{}; // offset chosen for an earlier shape

  retouch_template ();
};

enum class retouch_part
{
  shape,
  source
};
struct retouch_hit
{
  std::size_t index;
  retouch_part part;
  bool operator== (const retouch_hit &) const = default;
};

// turning one of a shape and its source leaves the other as it is
enum class retouch_motion
{
  move,
  turn,
  turn_both
};

std::vector<operation_record> &retouch_strokes (operation_values &values);
const std::vector<operation_record> &
retouch_strokes (const operation_values &values);
bool copies (const operation_record &stroke); // clone and heal have a source
// the shape from which the samples are taken
drawn_shape source_shape (const operation_record &stroke, pixel_rect domain);
// the last shape of a scale is on top, any shape is above any source
std::optional<retouch_hit> hit_stroke (const operation_values &values,
                                       int layer, pixel_rect domain,
                                       mask_point p);

// one pointer gesture. it computes complete settings from the accepted ones,
// so that a canceled gesture leaves nothing behind
class retouch_gesture
{
public:
  retouch_gesture (operation_values base, pixel_rect domain,
                   const retouch_template &next, mask_point at);
  retouch_gesture (operation_values base, pixel_rect domain,
                   retouch_hit grabbed, mask_point at,
                   retouch_motion motion = retouch_motion::move);

  // nothing as long as the drawing is not a shape yet
  std::optional<operation_values> update (mask_point p, float pressure = 1);
  std::size_t
  index () const
  {
    return grabbed.index;
  }

private:
  operation_values base;
  pixel_rect domain;
  mask_point origin;
  retouch_hit grabbed;
  retouch_motion motion = retouch_motion::move;
  std::optional<retouch_template> drawing;
  stroke line{};
};

// adjustments of one shape. they keep its center and stay in the valid range
void resize_stroke (operation_record &stroke, pixel_rect domain, float factor);
void soften_stroke (operation_record &stroke, float factor);
void turn_stroke (operation_record &stroke, pixel_rect domain, float angle);
}
