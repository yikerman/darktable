/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement colorequal_laws{
  .half_size
  = { .32f,
      "seed 123 switches effect fitting from a 4:1 grid to native resolution. "
      "the reference also gives .316071 on the same two inputs" },
  .negative = "UCS lightness is zero for nonpositive luminance"
};
}
