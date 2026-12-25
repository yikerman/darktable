/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include <limits>

namespace dt::ops
{
static operation_support
_support (const operation_values &, operation_grid grid)
{
  return monochrome_grid (grid).support ();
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
  .support = _support,
  .presets
  = { { "red filter", { { "a", 32.f }, { "b", 64.f }, { "size", 2.3f } } } }
};
}
