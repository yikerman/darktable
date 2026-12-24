/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/edit_binding.h"

namespace dt::ops
{
extern const operation_spec colisa_spec{
  "colisa", "contrast brightness saturation", color_model::lab,
  {{.key = "contrast", .label = "contrast", .initial = 0.f, .min = -1, .tooltip = "contrast adjustment"},
   {.key = "brightness", .label = "brightness", .initial = 0.f, .min = -1, .tooltip = "brightness adjustment"},
   {.key = "saturation", .label = "saturation", .initial = 0.f, .min = -1, .tooltip = "color saturation adjustment"}}
};
}
