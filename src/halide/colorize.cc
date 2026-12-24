/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class Colorize : public Generator<Colorize>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> lightness{ "lightness" }, a{ "a" }, b{ "b" }, source_mix{ "source_mix" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr mixed = lightness + source_mix * (input(x, y, 0) - 50.f);
    output(x, y, c) = mux(c, { mixed, a, b, 0.f });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Colorize, dt_colorize)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
