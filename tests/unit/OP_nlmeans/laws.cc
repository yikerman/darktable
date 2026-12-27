/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement nlmeans_laws{
  .half_size = { .014f, "the reference shrinks both the offset range and "
                        "its spacing, and sums fewer patch samples" }
};
}
