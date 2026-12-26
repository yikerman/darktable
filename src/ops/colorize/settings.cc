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
  .fields = { { .key = "hue",
                .value = &s::hue,
                .label = "hue",
                .display_scale = 360,
                .tooltip = "select the hue tone",
                .suffix = "°" },
              { .key = "saturation",
                .value = &s::saturation,
                .label = "saturation",
                .digits = 0,
                .display_scale = 100,
                .tooltip = "select the saturation shadow tone",
                .suffix = "%" },
              { .key = "lightness",
                .value = &s::lightness,
                .label = "lightness",
                .max = 100,
                .tooltip = "lightness of color",
                .suffix = "%" },
              { .key = "source_mix",
                .value = &s::source_mix,
                .label = "source mix",
                .max = 100,
                .tooltip = "mix value of source lightness",
                .suffix = "%" } },
  .order = 62
};
}
