/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement sigmoid_laws{
  .window = { 3e-5f, "the powers of the curve multiply a rounding" },
  .negative = "a film records no less than no light"
};
}
