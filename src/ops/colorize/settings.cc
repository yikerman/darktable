/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorize/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = colorize_settings;
extern const operation_spec colorize_spec = operation_definition<s>{
  .label = "colorize",
  .model = color_model::lab,
  .fields = { { "hue", &s::hue, "hue (°)", 0, 1, 1. / 360, 2, {}, 360 },
              { "saturation",
                &s::saturation,
                "saturation (%)",
                0,
                1,
                .01,
                2,
                {},
                100 },
              { "lightness", &s::lightness, "lightness (%)", 0, 100, 1 },
              { "source_mix", &s::source_mix, "source mix (%)", 0, 100, 1 } },
  .order = 62
};
}
