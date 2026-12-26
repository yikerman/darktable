/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/sigmoid/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = sigmoid_settings;
extern const operation_spec sigmoid_spec
    = operation_definition<s>{ .label = "sigmoid",
                               .model = color_model::rgb,
                               .fields = { { .key = "contrast",
                                             .value = &s::contrast,
                                             .label = "contrast",
                                             .min = .1,
                                             .max = 10,
                                             .digits = 3,
                                             .soft_min = .7,
                                             .soft_max = 3 },
                                           { "skew", &s::skew, "skew", -1, 1 },
                                           { .key = "white",
                                             .value = &s::white,
                                             .label = "target white",
                                             .min = .2,
                                             .max = 16,
                                             .display_scale = 100,
                                             .soft_min = .5,
                                             .soft_max = 1,
                                             .suffix = "%" },
                                           { .key = "black",
                                             .value = &s::black,
                                             .label = "target black",
                                             .max = .15,
                                             .digits = 4,
                                             .display_scale = 100,
                                             .soft_max = .01,
                                             .suffix = "%" } },
                               .uses_target = true,
                               .order = 45.3 };
}
