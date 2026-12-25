/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/overlay/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
extern const operation_spec overlay_spec
    = operation_definition<overlay_settings>{
        .label = "overlay",
        .model = color_model::rgb,
        .fields = { { "layer", &overlay_settings::layer, "picture" } },
        .order = 16.7
      };
}
