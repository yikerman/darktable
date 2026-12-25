/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// the gamut LUT wraps at +/- pi, with no repeated endpoint
template <typename Table>
Halide::Expr
lookup_gamut (const Table &lut, Halide::Expr hue)
{
  using namespace Halide;
  constexpr float pi = 3.141592653589793f;
  const Expr n = lut.dim (0).extent ();
  const Expr x = (hue + pi) * n / (2.f * pi);
  const Expr i = cast<int> (floor (x));
  return lerp (lut (i % n), lut ((i + 1) % n), x - floor (x));
}

inline Halide::Expr
soft_clip (Halide::Expr value, Halide::Expr knee, Halide::Expr maximum)
{
  using namespace Halide;
  const Expr span = maximum - knee;
  return select (value <= knee, value, span <= 0.f, maximum,
                 knee + (1.f - exp ((knee - value) / span)) * span);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
