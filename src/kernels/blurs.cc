/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Convolve : public Generator<Convolve>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> taps{ "taps" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    taps.dim (0).set_min (0);
    RDom t (0, taps.dim (0).extent () / 3);
    const Expr sx = x + cast<int> (taps (3 * t));
    const Expr sy = y + cast<int> (taps (3 * t + 1));
    const Func src = BoundaryConditions::repeat_edge (input);
    const Expr blurred = sum (taps (3 * t + 2) * src (sx, sy, c));
    output (x, y, c) = select (c == 3, input (x, y, c), blurred);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class Gaussian : public Generator<Gaussian>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Gaussian filter;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func src;
    src (x, y, c) = input (x, y, c);
    const auto limit
        = [] (Expr value, Expr) { return clamp (value, -1.e9f, 1.e9f); };
    const Func blurred = filter.blur (get_target (), input, src, 3, limit);
    output (x, y, c) = mux (c, { blurred (x, y, 0), blurred (x, y, 1),
                                 blurred (x, y, 2), input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Convolve, dt_blurs_convolve)
HALIDE_REGISTER_GENERATOR (Gaussian, dt_blurs_gaussian)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
