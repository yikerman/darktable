/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>
#include <array>

namespace dt
{
template<typename Table>
Halide::Expr lab_histogram(Table &histogram, Halide::Expr L)
{
  using namespace Halide;
  constexpr int bins = 2048;
  histogram.dim(0).set_bounds(0, bins);
  return histogram(cast<int>(clamp(L * bins / 100.f, 0.f, float(bins - 1))));
}

struct LabClusters
{
  static constexpr int size = 5;
  using Values = std::array<Halide::Expr, size>;
  Values distance, mapped_a, mapped_b;

  template<typename Table>
  LabClusters(Table &clusters, Halide::Expr a, Halide::Expr b)
  {
    clusters.dim(0).set_bounds(0, 6 * size);
    for(int k = 0; k < size; k++)
    {
      const Halide::Expr da = a - clusters(6 * k), db = b - clusters(6 * k + 1);
      distance[k] = da * da + db * db;
      mapped_a[k] = da * clusters(6 * k + 2) + clusters(6 * k + 4);
      mapped_b[k] = db * clusters(6 * k + 3) + clusters(6 * k + 5);
    }
  }

  std::array<Halide::Expr, 2> map(const Values &weights) const
  {
    using namespace Halide;
    Expr sum = 0.f, a = 0.f, b = 0.f;
    for(const Expr &w : weights) sum += w;
    for(int k = 0; k < size; k++)
    {
      const Expr w = weights[k] / select(sum > 0.f, sum, 1.f);
      a += w * mapped_a[k];
      b += w * mapped_b[k];
    }
    return { a, b };
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
