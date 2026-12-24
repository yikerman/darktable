/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/edit_binding.h"

namespace dt::ops
{
extern const operation_spec vibrance_spec{
  "vibrance", "vibrance", color_model::lab,
  {{.key = "amount", .label = "vibrance (%)", .initial = 25.f, .max = 100, .step = 1,
    .tooltip = "the amount of vibrance"}}
};
}
