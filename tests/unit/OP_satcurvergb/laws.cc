/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement satcurvergb_laws{
  .half_size
  = { .65f,
      "the radius counts samples at each scale (satcurvergb.c:860). "
      "halving doubles its footprint and changes the 3x3 noise estimate. "
      "seed 1807 damps a 1.74 brilliance factor toward 1 at different "
      "points" }
};
}
