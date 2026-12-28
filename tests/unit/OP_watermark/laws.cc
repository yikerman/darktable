/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
// a one-pixel stroke can disappear when rasterized on a different grid.
// coverage and smooth input lie in [0,1]. the cubic taps in pictures.cc:129
// have total negative weight 2 * (9/8) * (1/8) in two dimensions
extern const statement watermark_laws{
  .half_size = { 1.f + 9.f / 32,
                 "rasterized fine text can span the full coverage range" }
};
}
