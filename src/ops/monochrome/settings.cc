/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"
#include <limits>

namespace dt::ops
{
static input_area
_needs (const monochrome_settings &, const operation_frame &frame,
        output_area window)
{
  return around (window, monochrome_grid (frame).reach (), frame);
}

static operation_memory
_memory (const monochrome_settings &, const operation_frame &frame)
{
  return monochrome_grid (frame).memory ();
}

// a sampled Lab color can fall outside the drawn filter grid
static constexpr double _limit = std::numeric_limits<float>::max ();
using s = monochrome_settings;
extern const operation_spec monochrome_spec = operation_definition<s>{
  .label = "monochrome",
  .model = color_model::lab,
  .fields = { { .key = "highlights",
                .value = &s::highlights,
                .label = "highlights",
                .tooltip = "how much to keep highlights" },
              { .key = "a",
                .value = &s::a,
                .label = "filter a*",
                .min = -_limit,
                .max = _limit,
                .step = .1,
                .soft_min = -128,
                .soft_max = 128,
                .hidden = true },
              { .key = "b",
                .value = &s::b,
                .label = "filter b*",
                .min = -_limit,
                .max = _limit,
                .step = .1,
                .soft_min = -128,
                .soft_max = 128,
                .hidden = true },
              { .key = "size",
                .value = &s::size,
                .label = "filter size",
                .min = .5,
                .max = 3,
                .step = .1,
                .hidden = true } },
  .needs = _needs,
  .memory = _memory,
  .order = 64,
  .presets = { { "red filter", { .a = 32, .b = 64, .size = 2.3f } } }
};
}
