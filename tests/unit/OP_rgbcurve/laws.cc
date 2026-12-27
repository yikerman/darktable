/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement rgbcurve_laws{
  .window
  = { 2e-6f,
      "seed 918 reached 1.96e-6 relative error above white as a steep "
      "highlight power amplified scalar and SIMD rounding differences" }
};
}
