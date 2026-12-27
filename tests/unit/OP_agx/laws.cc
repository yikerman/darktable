/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement agx_laws{
  .half_size
  = { 3.f, "at zero brightness the look raises each channel to power 1000 "
           "before mixing colors. grading the cubic average does not preserve "
           "these edges (2.78 at seed 2457)" },
  .negative = "the log exposure curve floors inputs below black"
};
}
