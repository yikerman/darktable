/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement grain_laws{
  .half_size
  = { .12f, "the Fibonacci lattice integrates exposure over a larger "
            "pixel footprint before applying the paper curve" }
};
}
