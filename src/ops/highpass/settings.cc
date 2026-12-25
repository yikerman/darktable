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
  return highpass_blur.needs (params.get ("sharpness"), frame, window);
}

static operation_memory
_memory (const operation_values &, const operation_frame &)
{
  return highpass_blur.memory;
}

extern const operation_spec highpass_spec{
  "highpass",
  "highpass",
  color_model::lab,
  { { .key = "sharpness",
      .label = "sharpness (%)",
      .initial = 50.f,
      .max = 100,
      .step = 1,
      .tooltip = "the sharpness of the highpass filter" },
    { .key = "contrast",
      .label = "contrast boost (%)",
      .initial = 50.f,
      .max = 100,
      .step = 1,
      .tooltip = "the contrast of the highpass filter" } },
  _needs,
  _memory
};
}
