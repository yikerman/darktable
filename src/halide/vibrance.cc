/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class Vibrance : public Generator<Vibrance>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> amount{ "amount" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr a = input(x, y, 1), b = input(x, y, 2);
    const Expr weight = amount * sqrt(a * a + b * b) / 256.f;
    const Expr lightness = input(x, y, 0) * (1.f - .25f * weight);
    const Expr saturation = 1.f + weight;
    output(x, y, c) = mux(c, { lightness, a * saturation, b * saturation, input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Vibrance, dt_vibrance)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
