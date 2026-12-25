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
extern const operation_spec sigmoid_spec = operation_definition<s>{
  .label = "sigmoid",
  .model = color_model::rgb,
  .fields = { { "contrast", &s::contrast, "contrast", .1, 10 },
              { "skew", &s::skew, "skew", -1, 1 },
              { "white", &s::white, "target white", .2, 16 },
              { "black", &s::black, "target black", 0, .15, .0001, 6 } },
  .uses_target = true,
  .order = 45.3
};
}
