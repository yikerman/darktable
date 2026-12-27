/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/operation_definition.hpp"
#include "ops/colorreconstruct/grid.h"

namespace dt::ops
{
using s = colorreconstruct_settings;

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  const reconstruction_grid grid (p, frame);
  // slice reaches one node, blur two, and nearest splat half a node
  return around (window, int64_t (std::ceil (3.5 * grid.spatial)) + 2, frame);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  const reconstruction_grid grid (p, frame);
  // a window cuts at most two partial cells per axis, plus a slice endpoint
  const double cells_per_pixel = 1. / grid.spatial;
  const double edge
      = cells_per_pixel * (double (frame.bounds.width) + frame.bounds.height);
  const auto grids = 4 * 4 * sizeof (float) * grid.depth;
  return { std::size_t (std::ceil (grids * cells_per_pixel * cells_per_pixel)),
           std::size_t (std::ceil (grids * (3 * edge + 9))) };
}

extern const operation_spec colorreconstruct_spec = operation_definition<s>{
  .label = N_ ("color reconstruction"),
  .model = color_model::lab,
  .fields
  = { { .key = "threshold",
        .value = &s::threshold,
        .label = N_ ("threshold"),
        .min = 50,
        .max = 150,
        .tooltip = N_ ("pixels with lightness values above this threshold are "
                       "corrected") },
      { .key = "spatial",
        .value = &s::spatial,
        .label = N_ ("spatial extent"),
        .max = 1000,
        .tooltip = N_ (
            "how far to look for replacement colors in spatial dimensions") },
      { .key = "range",
        .value = &s::range,
        .label = N_ ("range extent"),
        .max = 50,
        .tooltip = N_ ("how far to look for replacement colors in the "
                       "luminance dimension") },
      { .key = "precedence",
        .value = &s::precedence,
        .label = N_ ("precedence"),
        .choices = { N_ ("none"), N_ ("saturated colors"), N_ ("hue") },
        .tooltip = N_ (
            "if and how to give precedence to specific replacement colors") },
      { .key = "hue",
        .value = &s::hue,
        .label = N_ ("hue"),
        .display_scale = 360,
        .tooltip = N_ ("the hue tone which should be given precedence over "
                       "other hue tones"),
        .suffix = "°" } },
  .needs = _needs,
  .memory = _memory,
  .order = 69
};
}
