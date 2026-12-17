/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "../common/box_filters.h"

#include <Halide.h>

namespace dt
{
// each pass averages only the intersection of the window with the image
// transpose the result so the next axis can use the same scan
inline Halide::Func box_rows(const Halide::Target &target, Halide::Func src,
                             Halide::Expr first, Halide::Expr extent, Halide::Expr radius,
                             const int channels)
{
  using namespace Halide;
  Var x, y, c;
  const Expr last = first + extent - 1;
  RDom seed(first, min(extent, radius + 1));
  RDom r(first + 1, extent - 1);
  const Expr left = r - radius - 1, right = r + radius;
  const Expr leaving = select(left >= first, src(max(first, left), y, c), 0.f);
  const Expr entering = select(right <= last, src(min(last, right), y, c), 0.f);

  Func rolling, mean;
  rolling(x, y, c) = undef<float>();
  rolling(first, y, c) = sum(src(seed, y, c));
  rolling(r, y, c) = rolling(r - 1, y, c) - leaving + entering;
  const Expr count = min(last, x + radius) - max(first, x - radius) + 1;
  mean(y, x, c) = rolling(x, y, c) / count;

  rolling.compute_root().bound(c, 0, channels);
  rolling.update(0).reorder(c, y).unroll(c);
  rolling.update(1).reorder(c, r, y).unroll(c);
  if(target.has_gpu_feature())
  {
    Var yi;
    rolling.reorder_storage(y, x, c);
    rolling.update(0).gpu_tile(y, yi, 128, TailStrategy::GuardWithIf);
    rolling.update(1).gpu_tile(y, yi, 128, TailStrategy::GuardWithIf);
  }
  else
  {
    rolling.update(0).parallel(y);
    rolling.update(1).parallel(y);
  }
  return mean;
}

template<typename Image>
Halide::Func box_mean(const Halide::Target &target, const Image &image, Halide::Func src,
                      Halide::Expr radius, const int channels, const int passes = BOX_ITERATIONS)
{
  for(int i = 0; i < passes; i++)
  {
    src = box_rows(target, src, image.dim(0).min(), image.dim(0).extent(), radius, channels);
    src = box_rows(target, src, image.dim(1).min(), image.dim(1).extent(), radius, channels);
  }
  return src;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
