/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/box_filters.h"
#include "model_grid.h"

namespace dt
{
// the sum over a window of w samples, without a subtraction, so that a sample
// outside of it leaves no trace. cut into blocks of w samples, a line has
// every window in at most two of them: tail is what it holds of the first
// block, and lead what it holds of the second. transpose each mean so both
// scans read adjacent columns together
inline Halide::Func
box_columns (const Halide::Target &target, Halide::Func src,
             Halide::Expr first, Halide::Expr extent, Halide::Expr radius,
             const int channels, const bool next_scan)
{
  using namespace Halide;
  Var x, y, c, part, xi, bi;
  const Expr last = first + extent - 1;
  radius = min (radius, extent - 1);
  const Expr w = 2 * radius + 1;
  // independent scans over some blocks each, but no more than the line has
  const Expr span = w * clamp (128 / w, 1, (extent + w - 1) / w);
  const Expr start = first - radius + part * span;
  const auto sample = [&] (const Expr &row)
    {
      return select (row >= first && row <= last,
                     src (x, clamp (row, first, last), c), 0.f);
    };

  // anchor the sums to absolute coordinates so a crop keeps the same
  // rounding. finish each partial block in the spare row for the lead
  const Expr left = first % w, right = (w - left) % w;
  Func sums, mean;
  RDom r (-right, span + right), s (0, 2, -left, span + left);
  sums (x, y, c, part) = undef<float> ();
  const Expr i = span - 1 - r;
  sums (x, min (i, span), c, part)
      = sample (start + i)
        + select ((r + right) % w == 0, 0.f,
                  sums (x, min (i + 1, span), c, part));
  const Expr lead = sums (x, span, c, part);
  const Expr j = max (s.y, 0);
  s.where (s.x == 0 || s.y >= 0);
  sums (x, select (s.x == 0, span, j), c, part)
      = select (s.x == 1, sums (x, j, c, part) + lead, (s.y + left) % w == 0,
                0.f, lead + sample (start + s.y + w - 1));
  const Expr count = min (last, y + radius) - max (first, y - radius) + 1;
  const Expr at = y - first;
  mean (y, x, c) = sums (x, at % span, c, at / span) / count;

  sums.bound (c, 0, channels).bound (y, 0, span + 1);
  sums.update (0).reorder (c, r, x, part).unroll (c);
  sums.update (1).reorder (s.x, c, s.y, x, part).unroll (s.x).unroll (c);
  if (target.has_gpu_feature ())
    {
      sums.compute_root ();
      for (int scan : { 0, 1 })
        sums.update (scan).gpu_tile (x, part, xi, bi, 128, 1,
                                     TailStrategy::GuardWithIf);
      // only the next scan needs a contiguous transpose. Let the final
      // consumer read and normalize the sum directly
      if (next_scan)
        schedule_channels (target, mean, y, x, c, channels);
    }
  else
    {
      // keep just one part of a vector of columns in scratch
      const int lanes = target.natural_vector_size<float> ();
      Var yi;
      mean.compute_root ()
          .bound (c, 0, channels)
          .split (x, x, xi, lanes, TailStrategy::GuardWithIf)
          .split (y, y, yi, span, TailStrategy::GuardWithIf)
          .reorder (c, xi, yi, y, x)
          .unroll (c)
          .vectorize (xi)
          .parallel (x);
      sums.compute_at (mean, y);
      sums.update (0)
          .reorder (c, x, r, part)
          .vectorize (x, lanes, TailStrategy::GuardWithIf);
      sums.update (1)
          .reorder (s.x, c, x, s.y, part)
          .vectorize (x, lanes, TailStrategy::GuardWithIf);
    }
  return mean;
}

template <typename Image>
Halide::Func
box_mean (const Halide::Target &target, const Image &image, Halide::Func src,
          Halide::Expr radius, const int channels,
          const int passes = BOX_ITERATIONS)
{
  for (int i = 0; i < passes; i++)
    {
      src = box_columns (target, src, image.dim (1).min (),
                         image.dim (1).extent (), radius, channels, true);
      src = box_columns (target, src, image.dim (0).min (),
                         image.dim (0).extent (), radius, channels,
                         i + 1 < passes);
    }
  return src;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
