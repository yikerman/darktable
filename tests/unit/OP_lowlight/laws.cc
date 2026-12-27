/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement lowlight_laws{
  .half_size
  = { .003f, "the scotopic response divides by X above a floor, then "
             "clips and mixes by a cubic curve of input lightness" }
};
}
