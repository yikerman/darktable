/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/box.h"

namespace dt::ops
{
static input_area
_needs (const operation_values &params, const operation_frame &frame,
        output_area window)
{
  return bloom_blur.needs (params.get ("size"), frame, window);
}

static operation_memory
_memory (const operation_values &, const operation_frame &)
{
  return bloom_blur.memory;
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
  _needs,
  _memory
};
}
