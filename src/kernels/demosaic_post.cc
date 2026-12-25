/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "median.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Smooth : public Generator<Smooth>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func p = BoundaryConditions::repeat_edge (input);
    const Expr inside = x > input.dim (0).min () && y > input.dim (1).min ()
                        && x < input.dim (0).max ()
                        && y < input.dim (1).max ();
    const auto smooth = [&] (int k)
      {
        const Expr delta = dt::median9 (
            [&] (int i, int j)
              { return p (x + i, y + j, k) - p (x + i, y + j, 1); });
        return select (inside, max (0.f, delta + input (x, y, 1)),
                       input (x, y, k));
      };
    output (x, y, c) = mux (
        c, { smooth (0), input (x, y, 1), smooth (2), input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class Box : public Generator<Box>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func samples = BoundaryConditions::repeat_edge (input);
    Expr total = 0.f, count = 0.f;
    for (int j = -1; j <= 1; j++)
      for (int i = -1; i <= 1; i++)
        {
          const Expr u = x + i, v = y + j;
          const Expr inside
              = u >= input.dim (0).min () && u <= input.dim (0).max ()
                && v >= input.dim (1).min () && v <= input.dim (1).max ();
          const Expr use = inside && sensor.color (u, v) == c;
          total += select (use, max (0.f, samples (u, v, 0)), 0.f);
          count += select (use, 1.f, 0.f);
        }
    output (x, y, c) = select (c == 3, 1.f, total / max (1.f, count));
    input.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
  }
};

class Mix : public Generator<Mix>
{
public:
  Input<Buffer<float, 3>> high{ "high" }, low{ "low" }, mask{ "mask" };
  Input<int> display{ "display" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr w = mask (x, y, 0);
    const Expr value = select (display != 0, high (x, y, c),
                               lerp (low (x, y, c), high (x, y, c), w));
    output (x, y, c)
        = select (c == 3, select (display != 0, w, high (x, y, 3)), value);
    dt::interleaved_rgba (low);
    mask.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_rgba (get_target (), high, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Mix, dt_demosaic_mix)
HALIDE_REGISTER_GENERATOR (Smooth, dt_demosaic_smooth)
HALIDE_REGISTER_GENERATOR (Box, dt_demosaic_box)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
