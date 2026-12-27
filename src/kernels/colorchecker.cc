/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class ColorChecker : public Generator<ColorChecker>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> table{ "table" };
  Input<int> patches{ "patches" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr width = patches + 4;
    table.dim (0).set_bounds (0, 3 * (patches + width));
    const Expr lab[] = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };

    RDom p (0, patches);
    Expr r2 = 0.f, distance = 0.f, norm = 0.f, dot = 0.f;
    for (int k = 0; k < 3; k++)
      {
        const Expr anchor = table (3 * p + k) - table (k);
        const Expr point = lab[k] - table (k);
        const Expr d = lab[k] - table (3 * p + k);
        r2 += d * d;
        distance += point * point;
        norm += anchor * anchor;
        dot += point * anchor;
      }
    // P^T w = 0 in the thin-plate solve cancels terms affine in the
    // anchor. remove them before rounding away the far-field correction
    const Expr scale = max (distance, 1.f);
    const Expr delta = norm - 2.f * dot;
    const Expr t = delta / scale;
    const Expr radial = r2 * log (max (r2, 1e-8f) / scale);
    // (1 + t) log(1 + t) - t loses its leading term near zero
    Expr series = 1.f / 42;
    for (int n = 6; n >= 2; --n)
      series = 1.f / (n * (n - 1)) - t * series;
    const Expr residual
        = select (abs (t) < .0625f, delta * t * series, radial - delta);
    const Expr phi = select (distance <= 1.f, radial,
                             norm * (1.f + log (scale)) + residual);
    const auto start = [&] (int k) { return 3 * patches + k * width; };
    const auto polynomial = [&] (int k)
      {
        const Expr base = start (k) + patches;
        return table (base) + table (base + 1) * lab[0]
               + table (base + 2) * lab[1] + table (base + 3) * lab[2];
      };
    Func value;
    value (x, y) = Tuple (polynomial (0), polynomial (1), polynomial (2));
    const auto accumulate = [&] (int k)
      { return value (x, y)[k] + table (start (k) + p) * phi; };
    value (x, y) = Tuple (accumulate (0), accumulate (1), accumulate (2));
    output (x, y, c) = mux (c, { value (x, y)[0], value (x, y)[1],
                                 value (x, y)[2], input (x, y, 3) });

    dt::interleaved_rgba (input);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    Var xi, yi;
    if (get_target ().has_gpu_feature ())
      {
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        value.compute_at (output, xi);
      }
    else
      {
        const int lanes = get_target ().natural_vector_size<float> ();
        output.split (x, x, xi, lanes, TailStrategy::GuardWithIf)
            .vectorize (xi)
            .parallel (y);
        value.compute_at (output, x).vectorize (x, lanes,
                                                TailStrategy::GuardWithIf);
        value.update ().vectorize (x, lanes, TailStrategy::GuardWithIf);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (ColorChecker, dt_colorchecker)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
