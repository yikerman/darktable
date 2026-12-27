/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement denoiseprofile_laws{
  .half_size
  = { 1.18f, "the reference changes both strength and inverse bias with "
             "scale. at seed 926, strength 593.8 multiplies the bias offset, "
             "yielding 1.17038 at the 95th percentile" },
  .negative = "the variance stabilizing power is defined on nonnegative signal"
};
}
