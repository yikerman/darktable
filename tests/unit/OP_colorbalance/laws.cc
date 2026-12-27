/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement colorbalance_laws{
  .half_size = { 1.5f, "grading and contrast raise light to steep powers "
                       "before averaging, magnifying small changes in the "
                       "Lab opponent differences" },
  .negative = "the reference grading curves clip their RGB bases at black"
};
}
