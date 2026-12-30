/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/masks/brush.h"
#include "ops/retouch/settings.h"

namespace dt::ops
{
enum class retouch_drawing
{
  circle,
  ellipse,
  path,
  brush
};

struct retouch_pick
{
  mask_point point;
  bool fixed;
};

struct retouch_template
{
  retouch_drawing kind = retouch_drawing::circle;
  float radius = .02f, border = .02f, path_border = .05f;
  masks::brush tip{};
  retouch_stroke values{};
  // default, repeated offset, or a point picked before the target
  std::variant<std::monostate, mask_point, retouch_pick> source{};

  mask_point offset (mask_point target) const;
  void add_vertex (stroke &path, mask_point at) const;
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

bool copies (const retouch_stroke &stroke); // clone and heal have a source
// the shape from which the samples are taken
drawn_shape source_shape (const retouch_stroke &stroke, pixel_rect domain);
// the last shape of a scale is on top, any shape is above any source
std::optional<retouch_hit> hit_stroke (const retouch_settings &values,
                                       int layer, pixel_rect domain,
                                       mask_point p);

// one pointer gesture. it computes complete settings from the accepted ones,
// so that a canceled gesture leaves nothing behind
class retouch_gesture
{
public:
  retouch_gesture (retouch_settings base, pixel_rect domain,
                   const retouch_template &next, mask_point at);
  retouch_gesture (retouch_settings base, pixel_rect domain,
                   retouch_hit grabbed, mask_point at,
                   retouch_motion motion = retouch_motion::move);

  // nothing as long as the drawing is not a shape yet
  std::optional<retouch_settings> update (mask_point p, float pressure = 1,
                                          bool release = false);
  std::optional<retouch_settings> adjust_brush (const retouch_template &next);
  void remember_source (retouch_template &next) const;
  const stroke &
  points () const
  {
    return line;
  }
  std::optional<retouch_settings> close_path (stroke path);
  std::size_t
  index () const
  {
    return grabbed.index;
  }

private:
  retouch_settings base;
  pixel_rect domain;
  mask_point origin;
  retouch_hit grabbed;
  retouch_motion motion = retouch_motion::move;
  std::optional<retouch_template> drawing;
  stroke line{};
  float last_pressure = 1;
};

// adjustments of one shape. they keep its center and stay in the valid range
void resize_stroke (retouch_stroke &stroke, pixel_rect domain, float factor);
void soften_stroke (retouch_stroke &stroke, float factor);
void turn_stroke (retouch_stroke &stroke, pixel_rect domain, float angle);
}
