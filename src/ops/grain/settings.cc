/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/grain/settings.h"
#include "ir/operation_definition.hpp"

#include <limits>

namespace dt::ops
{
using s = grain_settings;
extern const operation_spec grain_spec = operation_definition<s>{
  .label = N_ ("grain"),
  .model = color_model::lab,
  .fields
  = { { .key = "scale",
        .value = &s::scale,
        .label = N_ ("coarseness"),
        .min = float (20 / s::iso_factor),
        .max = float (6400 / s::iso_factor),
        .digits = 0,
        .display_scale = s::iso_factor,
        .tooltip = N_ ("the grain size (~ISO of the film)"),
        .suffix = " ISO" },
      { .key = "strength",
        .value = &s::strength,
        .label = N_ ("strength"),
        .max = 100,
        .tooltip = N_ ("the strength of applied grain"),
        .suffix = "%" },
      { .key = "midtones_bias",
        .value = &s::midtones_bias,
        .label = N_ ("mid-tones bias"),
        .max = 100,
        .tooltip = N_ ("amount of mid-tones bias from the photographic "
                       "paper response modeling. the greater the bias, "
                       "the more pronounced the fall off of the grain "
                       "in shadows and highlights"),
        .suffix = "%" },
      { .key = "seed",
        .value = &s::seed,
        .label = N_ ("seed"),
        .min = -1,
        .max = std::numeric_limits<std::int32_t>::max (),
        .hidden = true } },
  .memory = [] (const s &p, const operation_frame &) -> operation_memory
    {
      return { .fixed_bytes
               = p.strength == 0
                     ? 0
                     : s::response_size * s::response_size * sizeof (float) };
    },
  .order = 65
};
}
