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

class Bloom : public Generator<Bloom>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> radius{ "radius" };
  Input<float> scale{ "scale" }, threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func highlights;
    const Expr lightness = input (x, y, 0);
    const Expr scaled = lightness * scale;
    highlights (x, y, c) = select (scaled > threshold, scaled, 0.f);
    const Func blurred
        = dt::box_mean (get_target (), input, highlights, radius, 1);
    const Expr screen
        = 100.f - (100.f - lightness) * (100.f - blurred (x, y, 0)) / 100.f;
    output (x, y, c) = select (c == 0, screen, input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Bloom, dt_bloom)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
