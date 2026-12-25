/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class GraduatedND : public Generator<GraduatedND>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> density{ "density" }, offset{ "offset" }, dx{ "dx" },
      dy{ "dy" };
  Input<float[4]> color{ "color" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr distance = offset + x * dx + y * dy;
    const Expr coverage
        = clamp (.5f + select (density > 0.f, distance, -distance), 0.f, 1.f);
    const Expr factor = pow (2.f, abs (density) * coverage);
    const Expr tint = mux (c, { color[0], color[1], color[2], color[3] });
    const Expr filter = tint + (1.f - tint) * factor;
    const Expr value = input (x, y, c);
    output (x, y, c) = select (density > 0.f, value / filter, value * filter);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (GraduatedND, dt_graduatednd)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
