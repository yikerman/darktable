/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// three-tap hat transform from Marco Rossini's GIMP wavelet decomposition
template <typename Image>
Halide::Func
wavelet_low (const Image &input, Halide::Expr step)
{
  using namespace Halide;
  Var x, y, c;
  const auto neighbor = [&] (Expr pos, int axis, int sign)
    {
      const Expr lo = input.dim (axis).min (), hi = input.dim (axis).max ();
      const Expr sample = pos + sign * min (step, hi - lo);
      return clamp (select (sample<lo, 2 * lo - sample, sample> hi,
                            2 * hi - sample, sample),
                    lo, hi);
    };
  Func vertical, low;
  vertical (x, y, c) = 2.f * input (x, y, c)
                       + input (x, neighbor (y, 1, -1), c)
                       + input (x, neighbor (y, 1, 1), c);
  low (x, y, c)
      = (2.f * vertical (x, y, c) + vertical (neighbor (x, 0, -1), y, c)
         + vertical (neighbor (x, 0, 1), y, c))
        / 16.f;
  return low;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
