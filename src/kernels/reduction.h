/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// round the scale before multiplying. Automatic levels uses discrete
// percentiles
inline Halide::Expr
lightness_bin (Halide::Expr l, Halide::Expr last)
{
  return Halide::strict_float (last / 100.f) * l;
}

template <typename Histogram>
void
schedule_histogram (const Halide::Target &target, Histogram &bins,
                    Halide::Var i, Halide::RDom r, int lanes = 128,
                    Halide::Expr rows = 16)
{
  using namespace Halide;
  Var ii;
  if (target.has_feature (Target::Metal))
    {
      // Halide cannot emit atomic updates for Metal. Give each stripe
      // its own histogram, then reduce independently by bin
      Var stripe, lane;
      RVar group, row;
      Func partial
          = bins.update ()
                .split (r.y, group, row, rows, TailStrategy::GuardWithIf)
                .rfactor (group, stripe);
      partial.compute_root ().gpu_tile (i, stripe, ii, lane, 16, 16,
                                        TailStrategy::GuardWithIf);
      partial.update ().gpu_tile (stripe, lane, 32, TailStrategy::GuardWithIf);
      bins.update ().reorder (group, i).gpu_tile (i, ii, 128,
                                                  TailStrategy::GuardWithIf);
    }
  else
    {
      RVar xi, yi;
      bins.update ().atomic ().gpu_tile (r.x, r.y, xi, yi, 16, 16,
                                         TailStrategy::GuardWithIf);
    }
  bins.gpu_tile (i, ii, lanes, TailStrategy::GuardWithIf);
}

template <typename Histogram>
void
schedule_histogram_1d (const Halide::Target &target, Histogram &bins,
                       Halide::Var i, Halide::RDom r)
{
  using namespace Halide;
  if (target.has_gpu_feature ())
    schedule_histogram (target, bins, i, r);
  else
    {
      Var stripe;
      RVar yo, yi;
      Func partial = bins.update ()
                         .split (r.y, yo, yi, 64, TailStrategy::GuardWithIf)
                         .rfactor (yo, stripe);
      partial.compute_root ().parallel (stripe);
      partial.update ().parallel (stripe);
      bins.update ().reorder (i, yo);
    }
}

// keep one set of accumulators per line. CPU workers read along rows,
// neighboring GPU threads read adjacent columns. Both reduce in a fixed order
template <typename Image>
Halide::Func
sum_channels (const Halide::Target &target, const Image &domain,
              Halide::Func values, int channels)
{
  using namespace Halide;
  const bool gpu = target.has_gpu_feature ();
  const int axis = gpu ? 0 : 1;
  Var line, c;
  RDom sample (domain.dim (1 - axis).min (), domain.dim (1 - axis).extent ());
  RDom lines (domain.dim (axis).min (), domain.dim (axis).extent ());
  const Expr value = gpu ? values (line, sample, c) : values (sample, line, c);
  Func acc, total;
  acc (line, c) = cast (value.type (), 0);
  acc (line, c) += value;
  total (c) = sum (acc (lines, c));

  Func partials = acc.in ().compute_root ();
  partials.bound (c, 0, channels).reorder (c, line).unroll (c);
  acc.bound (c, 0, channels).reorder (c, line).unroll (c);
  acc.update ().reorder (c, line, sample).unroll (c);
  total.compute_root ().bound (c, 0, channels).unroll (c);
  if (gpu)
    {
      Var lane;
      partials.gpu_tile (line, lane, 128, TailStrategy::GuardWithIf);
      acc.compute_at (partials, lane);
      total.gpu_single_thread ();
    }
  else
    {
      partials.parallel (line);
      acc.compute_at (partials, line);
    }
  return total;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
