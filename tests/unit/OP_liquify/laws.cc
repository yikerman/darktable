/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"
namespace dt::laws
{
extern const statement liquify_laws{
  .half_size
  = { .02f, "stamp centers and radii round to the sampling lattice" },
  .folds = "overlapping pushes can reach the same sample from multiple places"
};
}
