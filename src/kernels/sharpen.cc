/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class Sharpen : public Generator<Sharpen>
{
  Var x, y, c;
  Func weights, vertical;

public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> radius{ "radius" };
  Input<float> falloff{ "falloff" }, amount{ "amount" },
      threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var t;
    RDom k (-radius, 2 * radius + 1);
    Func gaussian;
    gaussian (t) = exp (-falloff * t * t);
    weights (t) = gaussian (t) / sum (gaussian (k));

    const Func src = BoundaryConditions::repeat_edge (input);
    vertical (x, y) = sum (weights (k) * src (x, y + k, 0));
    const Expr blurred = sum (
        weights (k)
        * vertical (clamp (x + k, input.dim (0).min (), input.dim (0).max ()),
                    y));
    const Expr lightness = input (x, y, 0);
    const Expr diff = lightness - blurred;
    const Expr detail
        = max (diff - threshold, 0.f) + min (diff + threshold, 0.f);

    // the scheduler discards the halo around each tile
    const Expr interior = x >= input.dim (0).min () + radius
                          && x <= input.dim (0).max () - radius
                          && y >= input.dim (1).min () + radius
                          && y <= input.dim (1).max () - radius;
    output (x, y, c) = select (c == 0 && interior, lightness + amount * detail,
                               input (x, y, c));
  }

  void
  schedule ()
  {
    weights.compute_root ();
    vertical.compute_root ();
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        weights.gpu_single_thread ();
        vertical.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      vertical
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Sharpen, dt_sharpen)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
