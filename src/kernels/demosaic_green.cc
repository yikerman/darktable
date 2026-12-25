/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "reduction.h"

namespace
{
using namespace Halide;

struct Neighborhood
{
  Expr mean, contrast;

  Neighborhood (Expr a, Expr b, Expr c, Expr d)
      : mean ((a + b + c + d) * .25f),
        contrast ((abs (a - b) + abs (a - c) + abs (a - d) + abs (b - c)
                   + abs (c - d) + abs (b - d))
                  / 6.f)
  {
  }
};

template <bool Full> class MatchGreen : public Generator<MatchGreen<Full>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> column{ "column" }, row{ "row" };
  GeneratorInput<float> threshold{ "threshold" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr left = input.dim (0).min (), top = input.dim (1).min ();
    const Expr right = input.dim (0).max (), bottom = input.dim (1).max ();
    const Expr u = x - left, v = y - top;
    const Expr site = (u & 1) == column && (v & 1) == row;
    const Expr center = input (x, y, 0);
    const Target device_target = this->get_target ();
    if constexpr (Full)
      {
        // only complete pairs of the two green phases contribute to the ratio
        const Expr pair_x = x - (u & 1) + column, pair_y = y - (v & 1);
        const Expr paired = pair_y < bottom && pair_x < right - 1 + 2 * column;
        Func greens;
        greens (x, y, c) = select (
            paired && (v & 1) == c && (u & 1) == (column ^ c), center, 0.f);
        const Func totals = dt::sum_channels (device_target, input, greens, 2);
        const Expr a = totals (0), b = totals (1);
        output (x, y, c) = select (site && paired && a > 0.f && b > 0.f,
                                   max (0.f, center * (b / a)), center);
      }
    else
      {
        const Func p = BoundaryConditions::repeat_edge (input);
        const Neighborhood diag (p (x - 1, y - 1, 0), p (x + 1, y - 1, 0),
                                 p (x - 1, y + 1, 0), p (x + 1, y + 1, 0));
        const Neighborhood cross (p (x, y - 2, 0), p (x, y + 2, 0),
                                  p (x - 2, y, 0), p (x + 2, y, 0));
        const Expr inside = x >= left + 2 && y >= top + 2 && x <= right - 2
                            && y <= bottom - 2;
        const Expr match = site && inside && center < .95f && diag.mean > 0.f
                           && cross.mean > 0.f && diag.mean < 2.f * cross.mean
                           && diag.contrast < threshold
                           && cross.contrast < threshold;
        output (x, y, c) = select (
            match, max (0.f, strict_float (center * diag.mean / cross.mean)),
            center);
      }

    input.dim (2).set_bounds (0, 1).set_stride (1);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    output.bound (c, 0, 1).reorder (c, x, y).unroll (c);
    if (device_target.has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, device_target.natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
  }
};

}

HALIDE_REGISTER_GENERATOR (MatchGreen<true>, dt_demosaic_green_full)
HALIDE_REGISTER_GENERATOR (MatchGreen<false>, dt_demosaic_green_local)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
