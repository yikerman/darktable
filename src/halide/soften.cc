/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Soften : public Generator<Soften>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> radius{ "radius" };
  Input<float> brightness{ "brightness" }, saturation{ "saturation" }, amount{ "amount" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const dt::RGB hsl = dt::rgb_to_hsl({ input(x, y, 0), input(x, y, 1), input(x, y, 2) });
    const dt::RGB rgb = dt::hsl_to_rgb(hsl[0], clamp(hsl[1] * saturation, 0.f, 1.f),
                                       clamp(hsl[2] * brightness, 0.f, 1.f));
    Func exposed;
    exposed(x, y, c) = mux(c, { rgb[0], rgb[1], rgb[2] });
    const Func blurred = dt::box_mean(get_target(), input, exposed, radius, 3);
    // hsl2rgb sets the fourth component to zero before blending
    const Expr soft = select(c == 3, 0.f, blurred(x, y, min(c, 2)));
    output(x, y, c) = amount * soft + (1.f - amount) * input(x, y, c);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Soften, dt_soften)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
