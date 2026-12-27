/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement filmicrgb_laws{
  .half_size = { 1.f, "independent inpainting noise at different scales can "
                      "span the full output range" },
  .window
  = { 3e-5f,
      "the spline, power and hue projection amplify SIMD tail rounding" },
  .negative = "the logarithm starts at the scene black point"
};
}
