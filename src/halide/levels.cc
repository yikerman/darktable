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

class Levels : public Generator<Levels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> black{ "black" }, range{ "range" }, gamma{ "gamma" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr lightness = input(x, y, 0);
    const Expr mapped = 100.f * dt::levels(lightness / 100.f, black, range, gamma);
    const Expr scale = mapped / max(lightness, .01f);
    output(x, y, c) = mux(c, { mapped, input(x, y, 1) * scale, input(x, y, 2) * scale,
                               input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Levels, dt_levels)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
