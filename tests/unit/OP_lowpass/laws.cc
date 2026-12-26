/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement lowpass_laws{
  // the orders 1 and 2 are stronger at half the size, as in darktable
  .half_size = { .15f, "a derivative is taken from sample to sample" },
  .window = { 1e-4f, "a place in the bilateral grid is rounded" },
  .device = { 4e-2f, "a strong brightness is endlessly steep at black" },
  .negative = "the lightness curve starts at 0, as in darktable",
};
}
