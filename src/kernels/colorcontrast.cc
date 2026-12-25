/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class ColorContrast : public Generator<ColorContrast>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> a_steepness{ "a_steepness" }, a_offset{ "a_offset" };
  Input<float> b_steepness{ "b_steepness" }, b_offset{ "b_offset" };
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  Expr
  adjust (Expr value, Expr slope, Expr offset)
  {
    const Expr scaled = value * slope + offset;
    return select (unbound != 0, scaled, clamp (scaled, -128.f, 128.f));
  }

  void
  generate ()
  {
    Var x, y, c;
    const Expr a = adjust (input (x, y, 1), a_steepness, a_offset);
    const Expr b = adjust (input (x, y, 2), b_steepness, b_offset);
    output (x, y, c) = mux (c, { input (x, y, 0), a, b, input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (ColorContrast, dt_colorcontrast)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
