/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class Relight : public Generator<Relight>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> ev{ "ev" }, center{ "center" }, inverse_width{ "inverse_width" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr lightness = input(x, y, 0) / 100.f;
    const Expr distance = (lightness - center) * inverse_width;
    const Expr gain = pow(2.f, ev * exp(-distance * distance));
    output(x, y, c) = select(c == 0, 100.f * clamp(lightness * gain, 0.f, 1.f), input(x, y, c));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Relight, dt_relight)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
