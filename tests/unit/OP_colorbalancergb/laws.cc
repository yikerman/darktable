/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement colorbalancergb_laws{
  .half_size = { 1.f, "seed 2623 gives blue a signed power of -6.054. near "
                      "zero cubic resampling after the singularity can leave "
                      "a bright sample where resampling first gives black" },
  .device = { .0025f, "steep midtone powers amplify rounding in highlights. "
                      "at seed 13 JzAzBz differs by .002 at linear RGB "
                      "values above 350000" },
  .negative = "color balance clips negative input channels before grading"
};
}
