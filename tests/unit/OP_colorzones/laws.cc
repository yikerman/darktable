/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement colorzones_laws{
  .half_size
  = { .004f,
      "outside the knots a negative mixed hue wraps as a 16-bit code, "
      "while the interior clips (common/splines.cpp:774-834). cubic "
      "reduction crosses that jump at C*=32 on seed 343, giving .00333" }
};
}
