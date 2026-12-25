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
  return highpass_blur.support (params.get ("sharpness"), grid.scale);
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
  _support
};
}
