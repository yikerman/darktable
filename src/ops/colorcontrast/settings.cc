/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorcontrast/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = colorcontrast_settings;
extern const operation_spec colorcontrast_spec = operation_definition<s>{
  .label = N_ ("color contrast"),
  .model = color_model::lab,
  .fields = { { .key = "a_steepness",
                .value = &s::a_steepness,
                .label = N_ ("green-magenta contrast"),
                .max = 5,
                .tooltip = N_ (
                    "steepness of the a* curve in Lab\nlower values desaturate"
                    " greens and magenta while higher saturate them") },
              { .key = "b_steepness",
                .value = &s::b_steepness,
                .label = N_ ("blue-yellow contrast"),
                .max = 5,
                .tooltip = N_ (
                    "steepness of the b* curve in Lab\nlower values desaturate"
                    " blues and yellows while higher saturate them") } },
  .order = 56
};
}
