/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Colisa : public Generator<Colisa>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> contrast{ "contrast" };
  Input<float[3]> contrast_coeff{ "contrast_coeff" };
  Input<Buffer<float, 1>> brightness{ "brightness" };
  Input<float[3]> brightness_coeff{ "brightness_coeff" };
  Input<float> saturation{ "saturation" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    contrast.dim(0).set_bounds(0, 65536);
    brightness.dim(0).set_bounds(0, 65536);
    const Expr adjusted = dt::curve(contrast, contrast_coeff, input(x, y, 0) / 100.f);
    const Expr lightness = dt::curve(brightness, brightness_coeff, adjusted / 100.f);
    output(x, y, c) = mux(c, { lightness, input(x, y, 1) * saturation,
                               input(x, y, 2) * saturation, input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Colisa, dt_colisa)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
