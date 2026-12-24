/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "common/box_filters.h"
#include "develop/edit_binding.h"

namespace dt::ops
{
static operation_support _support(const operation_values &params, double scale)
{
  // two transposed planes plus the rolling sums and their initial values
  return {BOX_ITERATIONS * bloom_radius(params.get("size"), scale), 4 * sizeof(float)};
}

extern const operation_spec bloom_spec{
  "bloom", "bloom", color_model::lab,
  {{.key = "size", .label = "size (%)", .initial = 20.f, .max = 100, .step = 1, .tooltip = "the size of bloom"},
   {.key = "threshold", .label = "threshold (%)", .initial = 90.f, .max = 100, .step = 1,
    .tooltip = "the threshold of light"},
   {.key = "strength", .label = "strength (%)", .initial = 25.f, .max = 100, .step = 1,
    .tooltip = "the strength of bloom"}},
  _support
};
}
