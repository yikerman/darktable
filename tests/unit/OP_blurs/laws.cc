/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement blurs_laws{
  .half_size = { .02f, "the motion path is sampled again at half size. "
                       "radius 79 rounds to 40 and the reference differs "
                       "by .0181 at seed 30" }
};
}
