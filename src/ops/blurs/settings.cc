/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
extern const operation_spec blurs_spec = operation_definition<blurs_settings>{
  .label = "blurs",
  .model = color_model::rgb,
  .fields = { { .key = "radius",
                .value = &blurs_settings::radius,
                .label = "blur radius",
                .min = 1,
                .max = 128,
                .step = 1,
                .digits = 0,
                .soft_max = 64,
                .suffix = " px" } },
  .needs = [] (const blurs_settings &p, const operation_frame &frame,
               output_area window)
    { return around (window, p.reach (frame.scale), frame); },
  .order = 28.5
};
}
