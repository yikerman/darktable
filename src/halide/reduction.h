/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// round the scale before multiplying. Automatic levels uses discrete percentiles
inline Halide::Expr lightness_bin(Halide::Expr l, Halide::Expr last)
{
  return Halide::strict_float(last / 100.f) * l;
}

template<typename Histogram>
void schedule_histogram(const Halide::Target &target, Histogram &bins, Halide::Var i, Halide::RDom r)
{
  using namespace Halide;
  Var ii;
  if(target.has_feature(Target::Metal))
  {
    // Halide cannot emit atomic updates for Metal. Give each stripe
    // its own histogram, then reduce independently by bin
    Var stripe, lane;
    RVar group, row;
    Func partial = bins.update().split(r.y, group, row, 16, TailStrategy::GuardWithIf)
                     .rfactor(group, stripe);
    partial.compute_root().gpu_tile(i, stripe, ii, lane, 16, 16, TailStrategy::GuardWithIf);
    partial.update().gpu_tile(stripe, lane, 32, TailStrategy::GuardWithIf);
    bins.update().reorder(group, i).gpu_tile(i, ii, 128, TailStrategy::GuardWithIf);
  }
  else
  {
    RVar xi, yi;
    bins.update().atomic().gpu_tile(r.x, r.y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
  }
  bins.gpu_tile(i, ii, 128, TailStrategy::GuardWithIf);
}

template<typename Histogram>
void schedule_histogram_1d(const Halide::Target &target, Histogram &bins, Halide::Var i, Halide::RDom r)
{
  using namespace Halide;
  if(target.has_gpu_feature())
    schedule_histogram(target, bins, i, r);
  else
  {
    Var stripe;
    RVar yo, yi;
    Func partial = bins.update().split(r.y, yo, yi, 64, TailStrategy::GuardWithIf).rfactor(yo, stripe);
    partial.compute_root().parallel(stripe);
    partial.update().parallel(stripe);
    bins.update().reorder(i, yo);
  }
}

// use a fixed reduction order so worker completion order cannot change a threshold
template<typename Image>
Halide::Func sum_channels(const Halide::Target &target, const Image &domain, Halide::Func values, int channels)
{
  using namespace Halide;
  Var x, c;
  RDom rx(domain.dim(0).min(), domain.dim(0).extent());
  RDom ry(domain.dim(1).min(), domain.dim(1).extent());
  Func column, total;
  column(x, c) = sum(values(x, ry, c));
  total(c) = sum(column(rx, c));
  column.compute_root().bound(c, 0, channels).reorder(c, x).unroll(c);
  total.compute_root().bound(c, 0, channels).unroll(c);
  if(target.has_gpu_feature())
  {
    Var xi;
    column.gpu_tile(x, xi, 128, TailStrategy::GuardWithIf);
    total.gpu_single_thread();
  }
  else
    column.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(x);
  return total;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
