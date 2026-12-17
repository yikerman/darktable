/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class ColorCorrection : public Generator<ColorCorrection>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> a_scale{ "a_scale" }, a_base{ "a_base" };
  Input<float> b_scale{ "b_scale" }, b_base{ "b_base" };
  Input<float> saturation{ "saturation" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr lightness = input(x, y, 0);
    const Expr a = saturation * (input(x, y, 1) + lightness * a_scale + a_base);
    const Expr b = saturation * (input(x, y, 2) + lightness * b_scale + b_base);
    output(x, y, c) = mux(c, { lightness, a, b, input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorCorrection, dt_colorcorrection)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
