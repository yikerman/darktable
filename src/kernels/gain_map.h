/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
template <typename Map>
Halide::Expr
sample_gain_map (const Map &map, Halide::Expr u, Halide::Expr v,
                 Halide::Expr plane)
{
  using namespace Halide;
  const Expr xmax = map.dim (0).extent () - 1,
             ymax = map.dim (1).extent () - 1;
  const Expr x = clamp (u, 0.f, cast<float> (xmax)),
             y = clamp (v, 0.f, cast<float> (ymax));
  const Expr x0 = clamp (cast<int> (x), 0, xmax),
             y0 = clamp (cast<int> (y), 0, ymax);
  const Expr x1 = min (x0 + 1, xmax), y1 = min (y0 + 1, ymax);
  const Expr top = lerp (map (x0, y0, plane), map (x1, y0, plane), x - x0);
  const Expr bottom = lerp (map (x0, y1, plane), map (x1, y1, plane), x - x0);
  return lerp (top, bottom, y - y0);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
