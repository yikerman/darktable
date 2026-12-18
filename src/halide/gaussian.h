/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "model_grid.h"

namespace dt
{
struct LabClamp
{
  Halide::Expr unbound;

  Halide::Expr operator()(Halide::Expr value, Halide::Expr c) const
  {
    using namespace Halide;
    const Expr low = select(c == 0 || c == 3, 0.f, -128.f);
    const Expr high = select(c == 0, 100.f, c == 3, 1.f, 128.f);
    return select(unbound != 0, value, clamp(value, low, high));
  }
};

struct Gaussian
{
  Halide::GeneratorInput<float[8]> coefficients;

  explicit Gaussian(const char *name = "gaussian") : coefficients(name) {}

  // the two recurrences traverse a column from opposite ends. Transposing
  // the result lets the second axis reuse the same scan
  template<typename Clamp>
  Halide::Func columns(const Halide::Target &target, Halide::Func src,
                       Halide::Expr origin, Halide::Expr extent, const int channels, Clamp limit)
  {
    using namespace Halide;
    const Expr a0 = coefficients[0], a1 = coefficients[1], a2 = coefficients[2], a3 = coefficients[3];
    const Expr b1 = coefficients[4], b2 = coefficients[5], first = coefficients[6], last = coefficients[7];
    Var x, y, c;
    RDom r(0, extent);
    const Expr end = origin + extent - 1;
    Func bounded, scan, result;
    bounded(x, y, c) = limit(src(x, y, c), c);
    scan(x, y, c) = Tuple(first * bounded(x, origin, c), last * bounded(x, end, c));
    const Expr forward = a0 * bounded(x, origin + r, c) + a1 * bounded(x, max(origin, origin + r - 1), c);
    const Expr backward = a2 * bounded(x, min(end, end - r + 1), c) + a3 * bounded(x, min(end, end - r + 2), c);
    scan(x, r, c) = Tuple(forward - b1 * scan(x, r - 1, c)[0] - b2 * scan(x, r - 2, c)[0],
                          backward - b1 * scan(x, r - 1, c)[1] - b2 * scan(x, r - 2, c)[1]);
    result(y, x, c) = scan(x, y - origin, c)[0] + scan(x, end - y, c)[1];

    Var xi;
    if(target.has_gpu_feature())
    {
      scan.compute_root().bound(c, 0, channels).reorder(c, y, x).unroll(c)
          .gpu_tile(x, xi, 128, TailStrategy::GuardWithIf);
      scan.update().reorder(c, r, x).unroll(c).gpu_tile(x, xi, 128, TailStrategy::GuardWithIf);
    }
    else
    {
      // independent columns share a vector. Only that strip needs both directions
      const int lanes = target.natural_vector_size<float>();
      result.compute_root().bound(c, 0, channels).split(x, x, xi, lanes, TailStrategy::GuardWithIf)
            .reorder(c, y, xi, x).unroll(c).parallel(x);
      scan.compute_at(result, x).bound(c, 0, channels).reorder(c, x, y).unroll(c)
          .vectorize(x, lanes, TailStrategy::GuardWithIf);
      scan.update().reorder(c, x, r).unroll(c).vectorize(x, lanes, TailStrategy::GuardWithIf);
    }
    return result;
  }

  template<typename Image, typename Clamp>
  Halide::Func blur(const Halide::Target &target, const Image &image, Halide::Func src,
                    const int channels, Clamp limit)
  {
    // sum the opposing scans before starting the other axis so their two
    // planes can retire and the next scan reads contiguous columns
    Halide::Func vertical = columns(target, src, image.dim(1).min(), image.dim(1).extent(), channels, limit);
    if(target.has_gpu_feature())
    {
      const auto axes = vertical.args();
      schedule_channels(target, vertical, axes[0], axes[1], axes[2], channels);
    }
    return columns(target, vertical, image.dim(0).min(), image.dim(0).extent(), channels, limit);
  }

  template<typename Image>
  Halide::Func blur(const Halide::Target &target, const Image &image, Halide::Func src, const int channels)
  {
    return blur(target, image, src, channels, [](Halide::Expr value, Halide::Expr) { return value; });
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
