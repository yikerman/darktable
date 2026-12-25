/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
template <typename Image>
Halide::Expr
scharr_gradient (const Image &input, Halide::Func gray, Halide::Expr x,
                 Halide::Expr y)
{
  using namespace Halide;
  // the outer row and column use the closest interior gradient
  const Expr u = clamp (x, input.dim (0).min () + 1, input.dim (0).max () - 1);
  const Expr v = clamp (y, input.dim (1).min () + 1, input.dim (1).max () - 1);
  const Expr tl = gray (u - 1, v - 1), tr = gray (u + 1, v - 1);
  const Expr bl = gray (u - 1, v + 1), br = gray (u + 1, v + 1);
  constexpr float a = 47.f / 255.f, b = 162.f / 255.f;
  const Expr gx
      = a * (tl - tr + bl - br) + b * (gray (u - 1, v) - gray (u + 1, v));
  const Expr gy
      = a * (tl - bl + tr - br) + b * (gray (u, v - 1) - gray (u, v + 1));
  return sqrt (gx * gx + gy * gy);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
