/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement atrous_laws{
  .half_size
  = { .006f, "dyadic supports sample different gains and thresholds "
             "after reduction (0.00535 at seed 892)" }
};
}
