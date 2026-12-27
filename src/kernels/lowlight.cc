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

class Lowlight : public Generator<Lowlight>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> lut{ "lut" };
  Input<float> blueness{ "blueness" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    lut.dim (0).set_bounds (0, 65536);
    const dt::RGB lab = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    dt::RGB xyz = dt::lab_to_xyz (lab);
    // the red floor limits noise amplification in shadows
    const Expr ratio = (xyz[1] + xyz[2]) / max (xyz[0], .01f);
    const Expr scotopic
        = clamp (.5f * xyz[1] * (1.33f * (1.f + ratio) - 1.68f), 0.f, 1.f);

    const Expr weight = dt::lookup (lut, lab[0] / 100.f);
    const dt::RGB white = dt::lab_to_xyz ({ 100.f, 0.f, -blueness });
    for (int i = 0; i < 3; i++)
      xyz[i] = weight * xyz[i] + (1.f - weight) * scotopic * white[i];

    const dt::RGB result = dt::xyz_to_lab (xyz);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Lowlight, dt_lowlight)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
