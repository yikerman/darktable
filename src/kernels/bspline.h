/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "pointwise.h"

namespace dt
{
constexpr float binomial5_taps[]
    = { 1.f / 16.f, 4.f / 16.f, 6.f / 16.f, 4.f / 16.f, 1.f / 16.f };

// these wavelets share color-distance weights across channels. Compute
// the whole pixel before storing it to avoid reloading the neighborhood
template <typename Image, typename Output>
void
schedule_weighted_wavelet (const Halide::Target &target, Image &input,
                           Output &output, Halide::Var x, Halide::Var y,
                           Halide::Var c)
{
  using namespace Halide;
  if (!target.has_gpu_feature ())
    return schedule_rgba (target, input, output, x, y, c);

  interleaved_rgba (input);
  interleaved_rgba (output);
  Var xi, yi;
  output.bound (c, 0, 4).reorder (c, x, y).vectorize (c).gpu_tile (
      x, y, xi, yi, 128, 1, TailStrategy::GuardWithIf);
}

inline Halide::Expr
binomial5 (const Halide::Func &src, Halide::Expr x, Halide::Expr y,
           Halide::Expr c, Halide::Expr dx, Halide::Expr dy)
{
  Halide::Expr sum = 0.f;
  for (int k = -2; k <= 2; ++k)
    sum += binomial5_taps[k + 2] * src (x + k * dx, y + k * dy, c);
  return sum;
}

// each pass of the a trous decomposition clips its own negative values
inline Halide::Expr
bspline5 (const Halide::Func &src, Halide::Expr x, Halide::Expr y,
          Halide::Expr c, Halide::Expr dx, Halide::Expr dy)
{
  return Halide::max (binomial5 (src, x, y, c, dx, dy), 0.f);
}

template <typename Image>
Halide::Func
bspline (const Image &input, Halide::Expr step)
{
  using namespace Halide;
  Var x, y, c;
  const Func src = BoundaryConditions::repeat_edge (input);
  Func vertical, blur;
  vertical (x, y, c) = bspline5 (src, x, y, c, 0, step);
  blur (x, y, c) = bspline5 (vertical, x, y, c, step, 0);
  return blur;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
