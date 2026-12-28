/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/hazeremoval/settings.h"
#include "ir/operation_definition.hpp"
#include "ops/hazeremoval/process.h"

namespace dt::ops
{
static input_area
_needs (const hazeremoval_settings &params, const operation_frame &frame,
        output_area window)
{
  if (params.strength == 0)
    return next (window);
  return params.atmosphere
             ? around (window, haze_application_reach (frame.scale), frame)
             : frame.bounds;
}

static operation_memory
_memory (const hazeremoval_settings &params, const operation_frame &)
{
  if (params.strength == 0)
    return {};
  if (params.atmosphere)
    return haze_application_memory;
  return { std::max (haze_analysis_memory.bytes_per_pixel,
                     haze_application_memory.bytes_per_pixel),
           haze_analysis_memory.fixed_bytes,
           haze_analysis_memory.managed_bytes_per_pixel };
}

using s = hazeremoval_settings;
extern const operation_spec hazeremoval_spec = operation_definition<s>{
  .label = N_ ("haze removal"),
  .model = color_model::rgb,
  .fields = { { .key = "strength",
                .value = &s::strength,
                .label = N_ ("strength"),
                .min = -1,
                .tooltip = N_ ("amount of haze reduction") },
              { .key = "distance",
                .value = &s::distance,
                .label = N_ ("distance"),
                .digits = 3,
                .tooltip
                = N_ ("limit haze removal up to a specific spatial depth") } },
  .needs = _needs,
  .memory = _memory,
  .analysis
  = [] (const s &p, const operation_frame &) -> std::optional<analysis_memory>
    {
      if (p.strength == 0)
        return {};
      return analysis_memory{ haze_analysis_memory, 4 * sizeof (float) };
    },
  .order = 14
};
}
