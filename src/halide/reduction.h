/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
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
