/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement enlargecanvas_laws{
  .half_size
  = { .04f,
      "integer padding snaps on each grid, shifting the photograph's "
      "sample phase and placing a hard edge where cubic reduction blends" }
};
}
