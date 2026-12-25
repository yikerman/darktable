/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Highpass : public Generator<Highpass>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> radius{ "radius" };
  Input<float> contrast{ "contrast" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func inverted;
    const Expr lightness = input (x, y, 0);
    inverted (x, y, c) = 100.f - clamp (lightness, 0.f, 100.f);
    const Func blurred
        = dt::box_mean (get_target (), input, inverted, radius, 1);
    const Expr detail = lightness + blurred (x, y, 0) - 100.f;
    output (x, y, c)
        = select (c == 0, clamp (50.f + contrast * detail, 0.f, 100.f), c == 3,
                  input (x, y, 3), 0.f);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Highpass, dt_highpass)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
