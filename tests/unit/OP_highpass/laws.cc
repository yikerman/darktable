/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement highpass_laws{
  .half_size = { .12f, "the radius is a whole number of samples" },
  .window = { 3e-6f, "the contrast multiplies a rounding" },
  .bright = "it compares a lightness that ends at 100, as in darktable"
};
}
