/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/highpass/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/box.h"

namespace dt::ops
{
static input_area
_needs (const highpass_settings &params, const operation_frame &frame,
        output_area window)
{
  return highpass_blur.needs (params.sharpness, frame, window);
}

static operation_memory
_memory (const highpass_settings &, const operation_frame &)
{
  return highpass_blur.memory;
}

using s = highpass_settings;
extern const operation_spec highpass_spec = operation_definition<s>{
  .label = "highpass",
  .model = color_model::lab,
  .fields = { { .key = "sharpness",
                .value = &s::sharpness,
                .label = "sharpness",
                .max = 100,
                .tooltip = "the sharpness of the highpass filter",
                .suffix = "%" },
              { .key = "contrast",
                .value = &s::contrast,
                .label = "contrast boost",
                .max = 100,
                .tooltip = "the contrast of the highpass filter",
                .suffix = "%" } },
  .needs = _needs,
  .memory = _memory,
  .order = 34
};
}
