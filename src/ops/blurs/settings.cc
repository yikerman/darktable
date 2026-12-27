/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"
#include "ir/operation_definition.hpp"

#include <numbers>

namespace dt::ops
{
using s = blurs_settings;

static void
_add_shapes (operation_fields &fields)
{
  fields.emplace ("blur_radius", 8);
  fields.emplace ("type", 0);
  fields.emplace ("blades", 5);
  fields.emplace ("concavity", 1.f);
  fields.emplace ("linearity", 1.f);
  fields.emplace ("rotation", 0.f);
  fields.emplace ("angle", 0.f);
  fields.emplace ("curvature", 0.f);
  fields.emplace ("offset", 0.f);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  if (p.legacy_radius)
    return { .fixed_bytes = 27 * sizeof (float) };
  if (p.type == blur_type::gaussian)
    return { .bytes_per_pixel = 4 * 3 * sizeof (float),
             .fixed_bytes = 2 * 2 * 3 * sizeof (float)
                            * std::size_t (std::max (frame.bounds.width,
                                                     frame.bounds.height)) };
  const std::size_t width = 2 * p.reach (frame.scale) + 1;
  // shape and at most three floats per tap
  return { .fixed_bytes = 4 * width * width * sizeof (float) };
}

using std::numbers::pi;
extern const operation_spec blurs_spec = operation_definition<s>{
  .label = N_ ("blurs"),
  .model = color_model::rgb,
  .fields
  = { { .key = "blur_radius",
        .value = &s::radius,
        .label = N_ ("blur radius"),
        .min = 4,
        .max = 256,
        .step = 1,
        .digits = 0,
        .tooltip = N_ ("size of the blur in pixels\ncaution: doubling the "
                       "radius quadruples the run-time!"),
        .soft_max = 64,
        .suffix = " px" },
      { .key = "type",
        .value = &s::type,
        .label = N_ ("blur type"),
        .choices = { N_ ("lens"), N_ ("motion"), N_ ("gaussian") } },
      { .key = "blades",
        .value = &s::blades,
        .label = N_ ("diaphragm blades"),
        .min = 3,
        .max = 11,
        .step = 1,
        .digits = 0 },
      { .key = "concavity",
        .value = &s::concavity,
        .label = N_ ("concavity"),
        .min = 1,
        .max = 9,
        .tooltip
        = N_ ("shifts towards a star shape as value approaches blades-1") },
      { .key = "linearity",
        .value = &s::linearity,
        .label = N_ ("linearity"),
        .tooltip = N_ ("adjust straightness of edges from 0=perfect "
                       "circle\nto 1=completely straight") },
      { .key = "rotation",
        .value = &s::rotation,
        .label = N_ ("rotation"),
        .min = -pi / 2,
        .max = pi / 2,
        .display_scale = 180 / pi,
        .tooltip
        = N_ ("set amount by which to rotate shape around its center"),
        .suffix = "°" },
      { .key = "angle",
        .value = &s::angle,
        .label = N_ ("direction"),
        .min = -pi,
        .max = pi,
        .display_scale = -180 / pi,
        .tooltip = N_ ("orientation of the motion's path"),
        .suffix = "°" },
      { .key = "curvature",
        .value = &s::curvature,
        .label = N_ ("curvature"),
        .min = -2,
        .max = 2,
        .tooltip = N_ ("amount to curve the motion relative\nto its overall "
                       "orientation") },
      { .key = "offset",
        .value = &s::offset,
        .label = N_ ("offset"),
        .min = -1,
        .tooltip = N_ ("select which portion of the path to use,\nallowing "
                       "the path to become asymmetric") },
      { .key = "radius",
        .value = &s::legacy_radius,
        .label = N_ ("blur radius"),
        .max = 128,
        .step = 1,
        .digits = 0,
        .soft_min = 1,
        .soft_max = 64,
        .suffix = " px",
        .hidden = true } },
  .needs =
      [] (const s &p, const operation_frame &frame, output_area window)
    {
      return p.type == blur_type::gaussian
                 ? frame.bounds
                 : around (window, p.reach (frame.scale), frame);
    },
  .memory = _memory,
  .valid = [] (const s &p)
    { return !p.legacy_radius || p == s{ .legacy_radius = p.legacy_radius }; },
  .order = 28.55,
  .upgrades = { _add_shapes }
};
}
