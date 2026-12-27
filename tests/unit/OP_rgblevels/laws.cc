/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement rgblevels_laws{
  .half_size
  = { .015f, "clipping and steep power curves do not commute with averaging" },
  .window = { 4e-6f, "a gamma up to 10 amplifies scalar and vector rounding" },
  .negative = "the default luminance mapping clips below its black point"
};
}
