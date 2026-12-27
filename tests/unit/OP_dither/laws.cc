/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement dither_laws{
  .half_size
  = { 1.28125f, "quantization can span [0,1], and the half-size law's"
                " cubic filter can overshoot its range by 9/32" }
};
}
