/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorharmonizer/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = colorharmonizer_settings;

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  // the Deriche recurrences depend on both ends of the complete scan line
  return p.smoothing > 0 ? frame.bounds : next (window);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  operation_memory memory{ .fixed_bytes = 512 * sizeof (float) };
  if (p.smoothing > 0)
    {
      memory.bytes_per_pixel = 8 * sizeof (float);
      memory.fixed_bytes += 8 * sizeof (float)
                            * std::size_t (std::max (frame.bounds.width,
                                                     frame.bounds.height));
    }
  return memory;
}

static bool
_valid (const s &p)
{
  return std::ranges::all_of (p.custom_hue,
                              [] (float h) { return h >= 0 && h <= 1; })
         && std::ranges::all_of (p.node_saturation,
                                 [] (float v) { return v >= 0 && v <= 2; });
}

extern const operation_spec colorharmonizer_spec = operation_definition<s>{
  .label = N_ ("color harmonizer"),
  .model = color_model::rgb,
  .fields = {
      { .key = "rule", .value = &s::rule, .label = N_ ("harmony rule"),
        .choices = { N_ ("monochromatic"), N_ ("analogous"), N_ ("analogous complementary"),
                     N_ ("complementary"), N_ ("split complementary"), N_ ("dyad"), N_ ("triad"),
                     N_ ("tetrad"), N_ ("square"), N_ ("custom") }, .hidden = true },
      { .key = "anchor_hue", .value = &s::anchor_hue, .label = N_ ("anchor hue"),
        .hidden = true },
      { .key = "pull_strength", .value = &s::pull_strength,
        .label = N_ ("pull strength"),
        .tooltip = N_ ("how strongly off-harmony hues are pulled toward the nearest harmony node") },
      { .key = "neutral_protection", .value = &s::neutral_protection,
        .label = N_ ("neutral color protection"),
        .tooltip = N_ ("shield low-chroma colors from the correction") },
      { .key = "pull_width", .value = &s::pull_width, .label = N_ ("pull width"),
        .min = .25, .max = 4,
        .tooltip = N_ ("angular reach of each harmony node's attraction") },
      { .key = "custom_hue", .value = &s::custom_hue,
        .label = N_ ("custom node hue"), .hidden = true },
      { .key = "num_custom_nodes", .value = &s::num_custom_nodes,
        .label = N_ ("nodes"), .min = 2, .max = 4, .step = 1, .digits = 0,
        .tooltip = N_ ("number of active harmony nodes in custom mode") },
      { .key = "node_saturation", .value = &s::node_saturation,
        .label = N_ ("node saturation"), .max = 2, .hidden = true },
      { .key = "smoothing", .value = &s::smoothing, .label = N_ ("smoothing"),
        .max = 2, .tooltip = N_ ("spatial smoothing of the correction field") },
  },
  .needs = _needs,
  .memory = _memory,
  .valid = _valid,
  .order = 40.5,
  .reading = reading_domain::focused_input
};
}
