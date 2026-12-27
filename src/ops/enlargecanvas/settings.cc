/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/enlargecanvas/settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dt::ops
{
namespace
{
struct padded_axis
{
  int before, extent;
};

padded_axis
_layout (int samples, double scale, float first, float last)
{
  const double original = std::round (samples / scale);
  const double expanded
      = std::max (5., original + std::floor (original * first / 100.)
                          + std::floor (original * last / 100.));
  // snap native padding before projecting it onto the current sample grid
  const int padding
      = int (std::min (std::ceil ((expanded - original) * scale),
                       double (std::numeric_limits<int>::max () - samples)));
  const double position
      = first + last > 0 ? double (first) / (first + last) : .5;
  return { int (std::round (padding * position)), samples + padding };
}
}

frame_change
enlargecanvas_settings::geometry (const operation_frame &frame) const
{
  const auto horizontal
      = _layout (frame.bounds.width, frame.scale, percent_left, percent_right);
  const auto vertical = _layout (frame.bounds.height, frame.scale, percent_top,
                                 percent_bottom);
  const double dx = double (horizontal.before) - frame.bounds.x;
  const double dy = double (vertical.before) - frame.bounds.y;
  return { { 0, 0, horizontal.extent, vertical.extent },
           [dx, dy] (point_in<space::input> p) -> point_in<space::output>
             { return { p.x + dx, p.y + dy }; },
           [dx, dy] (point_in<space::output> p) -> point_in<space::input>
             { return { p.x - dx, p.y - dy }; } };
}

using s = enlargecanvas_settings;
extern const operation_spec enlargecanvas_spec = operation_definition<s>{
  .label = N_ ("enlarge canvas"),
  .model = color_model::rgb,
  .fields = { { .key = "percent_left",
                .value = &s::percent_left,
                .label = N_ ("percent left"),
                .max = 100,
                .tooltip = N_ ("how much to enlarge the canvas to the left as "
                               "a percentage of the original image width"),
                .suffix = "%" },
              { .key = "percent_right",
                .value = &s::percent_right,
                .label = N_ ("percent right"),
                .max = 100,
                .tooltip = N_ ("how much to enlarge the canvas to the right "
                               "as a percentage of the original image width"),
                .suffix = "%" },
              { .key = "percent_top",
                .value = &s::percent_top,
                .label = N_ ("percent top"),
                .max = 100,
                .tooltip = N_ ("how much to enlarge the canvas to the top as "
                               "a percentage of the original image height"),
                .suffix = "%" },
              { .key = "percent_bottom",
                .value = &s::percent_bottom,
                .label = N_ ("percent bottom"),
                .max = 100,
                .tooltip = N_ ("how much to enlarge the canvas to the bottom "
                               "as a percentage of the original image height"),
                .suffix = "%" },
              { .key = "color",
                .value = &s::color,
                .label = N_ ("color"),
                .choices = { N_ ("green"), N_ ("red"), N_ ("blue"),
                             N_ ("black"), N_ ("white") },
                .tooltip = N_ ("select the color of the enlarged canvas") } },
  .needs = [] (const s &p, const operation_frame &frame, output_area window)
    { return source_area (p.geometry (frame), frame.bounds, window); },
  .geometry = [] (const s &p, const operation_frame &frame)
    { return p.geometry (frame); },
  .order = 16.5
};
}
