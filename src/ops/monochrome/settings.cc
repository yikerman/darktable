/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include <limits>

namespace dt::ops
{
static input_area
_needs (const operation_values &, const operation_frame &frame,
        output_area window)
{
  return around (window, monochrome_grid (frame).reach (), frame);
}

static operation_memory
_memory (const operation_values &, const operation_frame &frame)
{
  return monochrome_grid (frame).memory ();
}

// a sampled Lab color can fall outside the drawn filter grid
static constexpr double _limit = std::numeric_limits<float>::max ();
extern const operation_spec monochrome_spec{
  .name = "monochrome",
  .label = "monochrome",
  .model = color_model::lab,
  .fields = { { .key = "highlights",
                .label = "highlights",
                .initial = 0.f,
                .tooltip = "how much to keep highlights" },
              { .key = "a",
                .label = "filter a*",
                .initial = 0.f,
                .min = -_limit,
                .max = _limit,
                .step = .1,
                .soft_min = -128,
                .soft_max = 128 },
              { .key = "b",
                .label = "filter b*",
                .initial = 0.f,
                .min = -_limit,
                .max = _limit,
                .step = .1,
                .soft_min = -128,
                .soft_max = 128 },
              { .key = "size",
                .label = "filter size",
                .initial = 2.f,
                .min = .5,
                .max = 3,
                .step = .1 } },
  .needs = _needs,
  .memory = _memory,
  .presets
  = { { "red filter", { { "a", 32.f }, { "b", 64.f }, { "size", 2.3f } } } }
};
}
