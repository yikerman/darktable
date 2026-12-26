/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement soften_laws{
  .half_size = { .04f, "rounding the radius up at half size widens each of "
                       "eight box means by up to one full-size sample on "
                       "each side, and HSL clipping precedes the blur" }
};
}
