/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/velvia/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = velvia_settings;
extern const operation_spec velvia_spec = operation_definition<s>{
  .label = "velvia",
  .model = color_model::rgb,
  .fields = { { "strength", &s::strength, "strength (%)", 0, 100, 1 },
              { "bias", &s::bias, "mid-tones bias" } },
  .order = 57
};
}
