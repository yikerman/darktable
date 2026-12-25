/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/box.h"

namespace dt::ops
{
static operation_support
_support (const operation_values &params, operation_grid grid)
{
  return bloom_blur.support (params.get ("size"), grid.scale);
}

extern const operation_spec bloom_spec{
  "bloom",
  "bloom",
  color_model::lab,
  { { .key = "size",
      .label = "size (%)",
      .initial = 20.f,
      .max = 100,
      .step = 1,
      .tooltip = "the size of bloom" },
    { .key = "threshold",
      .label = "threshold (%)",
      .initial = 90.f,
      .max = 100,
      .step = 1,
      .tooltip = "the threshold of light" },
    { .key = "strength",
      .label = "strength (%)",
      .initial = 25.f,
      .max = 100,
      .step = 1,
      .tooltip = "the strength of bloom" } },
  _support
};
}
