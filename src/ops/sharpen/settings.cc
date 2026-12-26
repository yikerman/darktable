/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/sharpen/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = sharpen_settings;

extern const operation_spec sharpen_spec = operation_definition<s>{
  .label = N_ ("sharpen"),
  .model = color_model::lab,
  .fields = { { .key = "radius",
                .value = &s::radius,
                .label = N_ ("radius"),
                .max = 99,
                .digits = 3,
                .tooltip = N_ ("spatial extent of the unblurring"),
                .soft_max = 8 },
              { .key = "amount",
                .value = &s::amount,
                .label = N_ ("amount"),
                .max = 2,
                .digits = 3,
                .tooltip = N_ ("strength of the sharpen") },
              { .key = "threshold",
                .value = &s::threshold,
                .label = N_ ("threshold"),
                .max = 100,
                .digits = 3,
                .tooltip = N_ ("threshold to activate sharpen") } },
  .needs = [] (const s &p, const operation_frame &frame, output_area window)
    { return around (window, p.reach (frame), frame); },
  .memory = [] (const s &p, const operation_frame &frame) -> operation_memory
    {
      if (const int radius = p.reach (frame))
        return { sizeof (float),
                 (2 * std::size_t (radius) + 1) * sizeof (float) };
      return {};
    },
  .order = 35,
  .presets = { { N_ ("sharpen"), {} } }
};
}
