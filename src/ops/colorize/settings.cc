/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_binding.h"

namespace dt::ops
{
extern const operation_spec colorize_spec{
  "colorize",
  "colorize",
  color_model::lab,
  { { "hue", "hue (°)", 0.f, 0, 1, 1. / 360, 2, {}, 360 },
    { "saturation", "saturation (%)", .5f, 0, 1, .01, 2, {}, 100 },
    { "lightness", "lightness (%)", 50.f, 0, 100, 1, 2 },
    { "source_mix", "source mix (%)", 50.f, 0, 100, 1, 2 } }
};
}
