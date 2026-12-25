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
// transpose each mean so both scans read adjacent columns together
inline Halide::Func
box_columns (const Halide::Target &target, Halide::Func src,
             Halide::Expr first, Halide::Expr extent, Halide::Expr radius,
             const int channels, const bool next_scan)
{
  using namespace Halide;
  Var x, y, c, block, xi, bi;
  const Expr last = first + extent - 1;
  radius = min (radius, extent - 1);

  // keep the cost of seeding independent scans linear in the image size.
  // balance their lengths to pad at most one extra row per block
  const Expr blocks = max (1, extent / max (128, 2 * radius + 1));
  const Expr span = (extent + blocks - 1) / blocks;
  const Expr start = first + block * span;
  const auto sample = [&] (const Expr &row)
    {
      return select (row >= first && row <= last,
                     src (x, clamp (row, first, last), c), 0.f);
    };

  Func initial, rolling, mean;
  RDom window (-radius, 2 * radius + 1), r (0, span);
  initial (x, c, block) = sum (sample (start + window));
  rolling (x, y, c, block) = undef<float> ();
  const Expr prev = rolling (x, max (r - 1, 0), c, block);
  rolling (x, r, c, block) = select (r == 0, initial (x, c, block),
                                     prev - sample (start + r - radius - 1)
                                         + sample (start + r + radius));

  const Expr count = min (last, y + radius) - max (first, y - radius) + 1;
  const Expr i = y - first;
  mean (y, x, c) = rolling (x, i % span, c, i / span) / count;

  rolling.bound (c, 0, channels);
  initial.bound (c, 0, channels).reorder (c, x, block).unroll (c);
  if (target.has_gpu_feature ())
    {
      rolling.compute_root ();
      rolling.update ()
          .reorder (c, r, x, block)
          .unroll (c)
          .gpu_tile (x, block, xi, bi, 128, 1, TailStrategy::GuardWithIf);
      initial.compute_at (rolling, xi);
      // only the next scan needs a contiguous transpose. Let the final
      // consumer read and normalize the running sum directly
      if (next_scan)
        schedule_channels (target, mean, y, x, c, channels);
    }
  else
    {
      // keep just one segment of a vector of columns in scratch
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
      rolling.compute_at (mean, y);
      rolling.update ()
          .reorder (c, x, r, block)
          .unroll (c)
          .vectorize (x, lanes, TailStrategy::GuardWithIf);
      initial.compute_at (mean, y).vectorize (x, lanes,
                                              TailStrategy::GuardWithIf);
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
