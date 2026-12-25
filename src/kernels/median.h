/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>
#include <array>

namespace dt
{
inline Halide::Expr
median3 (Halide::Expr a, Halide::Expr b, Halide::Expr c)
{
  using namespace Halide;
  return max (min (a, b), min (c, max (a, b)));
}

template <typename Sample>
Halide::Expr
median9 (Sample sample)
{
  using namespace Halide;
  std::array<Expr, 3> low, mid, high;
  for (int i = 0; i < 3; i++)
    {
      const Expr a = sample (-1, i - 1);
      const Expr b = sample (0, i - 1);
      const Expr c = sample (1, i - 1);
      low[i] = min (a, min (b, c));
      mid[i] = median3 (a, b, c);
      high[i] = max (a, max (b, c));
    }
  return median3 (max (low[0], max (low[1], low[2])),
                  median3 (mid[0], mid[1], mid[2]),
                  min (high[0], min (high[1], high[2])));
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
