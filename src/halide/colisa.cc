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
  Input<float> contrast{ "contrast" }, brightness{ "brightness" };
  Input<float> saturation{ "saturation" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr lightness = dt::adjust_lightness(input(x, y, 0), 1.f + contrast, 2.f * brightness, 20.f);
    output(x, y, c) = select(c == 0, lightness, c == 3, input(x, y, c), input(x, y, c) * (1.f + saturation));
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
