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
  return params.strength == 0 ? next (window) : frame.bounds;
}

static operation_memory
_memory (const hazeremoval_settings &params, const operation_frame &)
{
  if (params.strength == 0)
    return {};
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
  .order = 14
};
}
