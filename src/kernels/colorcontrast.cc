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
  Input<float> a_steepness{ "a_steepness" }, b_steepness{ "b_steepness" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr a = input (x, y, 1) * a_steepness;
    const Expr b = input (x, y, 2) * b_steepness;
    output (x, y, c) = mux (c, { input (x, y, 0), a, b, input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (ColorContrast, dt_colorcontrast)
