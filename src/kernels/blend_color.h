/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color.h"

namespace dt
{
// dt_RGB_2_HSL uses the HSV achromatic threshold and leaves saturation
// unbounded
inline RGB
blend_hsl (const RGB &v)
{
  using namespace Halide;
  const Expr high = max (v[0], v[1], v[2]), low = min (v[0], v[1], v[2]);
  const Expr delta = high - low, l = (high + low) * .5f;
  const Expr chromatic = abs (high) > 1e-6f && delta > 1e-6f;
  const Expr span = select (l < .5f, high + low, 2.f - high - low);
  const Expr h = hue (v, high, delta);
  return { select (chromatic && h < 1.f, h, 0.f),
           select (chromatic, delta / span, 0.f), l };
}

// _dt_Hue_2_RGB assigns exactly one turn to the start of the last sector
inline Halide::Expr
blend_hue_sector (Halide::Expr h)
{
  return Halide::select (h == 1.f, 5.f / 6.f, h);
}

inline RGB
blend_lch (const RGB &lab)
{
  using namespace Halide;
  constexpr float tau = 6.283185307179586f;
  const Expr a = lab[1], b = lab[2];
  const Expr chroma = sqrt (a * a + b * b);
  const Expr h = atan2 (b, a) / tau;
  // a* and b* subtract two rounded terms near f(Y). their rounding
  // uncertainty gives no hue, just like an exact neutral
  const Expr error = abs (lab[0] + 16.f) * (0x1p-22f / 116.f);
  const Expr neutral = abs (a) <= 500.f * error && abs (b) <= 200.f * error;
  return { lab[0], chroma, select (neutral, 1.f, h > 0.f, h, h + 1.f) };
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
