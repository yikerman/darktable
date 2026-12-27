/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"
namespace dt::laws
{
extern const statement basecurve_laws{
  .half_size = { .66f, "a curve ending below one jumps at white. Fusion "
                       "spreads that jump across levels at different scales" },
  .negative = "basecurve.c:1043 clips each channel after rescaling"
};
}
