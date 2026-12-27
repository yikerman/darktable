/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/censorize/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
static input_area
_needs (const censorize_settings &p, const operation_frame &frame,
        output_area window)
{
  // the two Gaussian recurrences start at opposite ends of each scan line
  if (p.radius_1 > 0 || p.radius_2 > 0)
    return frame.bounds;
  const int extent = std::max (frame.bounds.width, frame.bounds.height);
  return around (window, 2LL * p.block_radius (frame.scale, extent), frame);
}

static operation_memory
_memory (const censorize_settings &p, const operation_frame &frame)
{
  const int extent = std::max (frame.bounds.width, frame.bounds.height);
  operation_memory memory;
  if (p.radius_1 > 0 || p.radius_2 > 0)
    {
      memory.bytes_per_pixel = 4 * 4 * sizeof (float);
      memory.fixed_bytes = 2 * 2 * 4 * sizeof (float) * std::size_t (extent);
    }
  if (p.radius_2 > 0
      && (p.radius_1 > 0 || p.block_radius (frame.scale, extent)))
    memory.managed_bytes_per_pixel = 4 * sizeof (float);
  return memory;
}

using s = censorize_settings;
extern const operation_spec censorize_spec = operation_definition<s>{
  .label = N_ ("censorize"),
  .model = color_model::rgb,
  .fields
  = { { .key = "radius_1",
        .value = &s::radius_1,
        .label = N_ ("input blur radius"),
        .max = 500,
        .tooltip = N_ ("radius of gaussian blur before pixelization") },
      { .key = "pixelate",
        .value = &s::pixelate,
        .label = N_ ("pixelization radius"),
        .max = 500,
        .tooltip = N_ ("radius of the intermediate pixelization") },
      { .key = "radius_2",
        .value = &s::radius_2,
        .label = N_ ("output blur radius"),
        .max = 500,
        .tooltip = N_ ("radius of gaussian blur after pixelization") },
      { .key = "noise",
        .value = &s::noise,
        .label = N_ ("noise level"),
        .tooltip = N_ ("amount of noise to add at the end") } },
  .needs = _needs,
  .memory = _memory,
  .order = 28.53
};
}
