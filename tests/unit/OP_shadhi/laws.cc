/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement shadhi_laws{
  .half_size = { .012f, "sampling and Gaussian edge continuation change the "
                        "base before nonlinear overlay" },
  .window
  = { 4e-6f, "bilateral interpolation rounds relative to the tile origin" },
};
}
