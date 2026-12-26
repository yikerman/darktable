/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement scalepixels_laws{
  .half_size = { .036f, "rounding the stretched extent and using the first "
                        "sample as the anchor can shift the compared lattices "
                        "by one full-resolution pixel, and the smooth "
                        "fixture varies by at most .03 per pixel" }
};
}
