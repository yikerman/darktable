/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_binding.h"

namespace dt::ops
{
extern const operation_spec velvia_spec{
  "velvia",
  "velvia",
  color_model::rgb,
  { { "strength", "strength (%)", 25.f, 0, 100, 1, 2 },
    { "bias", "mid-tones bias", 1.f, 0, 1, .01, 2 } }
};
}
