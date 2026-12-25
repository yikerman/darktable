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

void
_schedule (const Target &target, GeneratorInput<Buffer<float, 3>> &input,
           GeneratorOutput<Buffer<float, 3>> &output, Var x, Var y, Var c)
{
  input.dim (2).set_bounds (0, 1).set_stride (1);
  output.dim (2).set_bounds (0, 1).set_stride (1);
  output.bound (c, 0, 1).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    output
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

// only complete pairs of the two green phases of a sensor are compared. the
// first green of its first row is at the given column
struct GreenPairs
{
  Expr u, v, paired;

  GreenPairs (Expr x, Expr y, Expr left, Expr top, Expr right, Expr bottom,
              Expr column)
      : u (x - left), v (y - top),
        paired (y - (v & 1) < bottom
                && x - (u & 1) + column < right - 1 + 2 * column)
  {
  }
};

// the sums of both green phases over the complete sensor
class GreenSums : public Generator<GreenSums>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> column{ "column" };
  Output<Buffer<float, 1>> sums{ "sums" };

  void
  generate ()
  {
    Var x, y, c;
    const GreenPairs pairs (x, y, input.dim (0).min (), input.dim (1).min (),
                            input.dim (0).max (), input.dim (1).max (),
                            column);
    Func greens;
    greens (x, y, c) = select (pairs.paired && (pairs.v & 1) == c
                                   && (pairs.u & 1) == (column ^ c),
                               input (x, y, 0), 0.f);
    sums (c) = dt::sum_channels (get_target (), input, greens, 2) (c);
    input.dim (2).set_bounds (0, 1).set_stride (1);
    sums.dim (0).set_bounds (0, 2);
    if (get_target ().has_gpu_feature ())
      sums.bound (c, 0, 2).unroll (c).gpu_single_thread ();
  }
};

// scale the first phase, in a window of the given sensor
class ScaleGreen : public Generator<ScaleGreen>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> column{ "column" };
  Input<int> left{ "left" }, top{ "top" }, right{ "right" },
      bottom{ "bottom" };
  Input<float> ratio{ "ratio" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const GreenPairs pairs (x, y, left, top, right, bottom, column);
    const Expr center = input (x, y, 0);
    output (x, y, c) = select (pairs.paired && (pairs.v & 1) == 0
                                   && (pairs.u & 1) == column,
                               max (0.f, center * ratio), center);
    _schedule (get_target (), input, output, x, y, c);
  }
};

class MatchGreen : public Generator<MatchGreen>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> column{ "column" }, row{ "row" };
  Input<float> threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr left = input.dim (0).min (), top = input.dim (1).min ();
    const Expr right = input.dim (0).max (), bottom = input.dim (1).max ();
    const Expr site = ((x - left) & 1) == column && ((y - top) & 1) == row;
    const Expr center = input (x, y, 0);
    const Func p = BoundaryConditions::repeat_edge (input);
    const Neighborhood diag (p (x - 1, y - 1, 0), p (x + 1, y - 1, 0),
                             p (x - 1, y + 1, 0), p (x + 1, y + 1, 0));
    const Neighborhood cross (p (x, y - 2, 0), p (x, y + 2, 0),
                              p (x - 2, y, 0), p (x + 2, y, 0));
    const Expr inside
        = x >= left + 2 && y >= top + 2 && x <= right - 2 && y <= bottom - 2;
    const Expr match = site && inside && center < .95f && diag.mean > 0.f
                       && cross.mean > 0.f && diag.mean < 2.f * cross.mean
                       && diag.contrast < threshold
                       && cross.contrast < threshold;
    output (x, y, c) = select (
        match, max (0.f, strict_float (center * diag.mean / cross.mean)),
        center);
    _schedule (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (GreenSums, dt_demosaic_green_sums)
HALIDE_REGISTER_GENERATOR (ScaleGreen, dt_demosaic_green_scale)
HALIDE_REGISTER_GENERATOR (MatchGreen, dt_demosaic_green_local)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
