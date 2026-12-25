/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class Velvia : public Generator<Velvia>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> strength{ "strength" }, bias{ "bias" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr r = input (x, y, 0), g = input (x, y, 1), b = input (x, y, 2);
    const Expr hi = max (r, g, b), lo = min (r, g, b);
    const Expr lightness = (hi + lo) * .5f;
    const Expr range
        = select (lightness <= .5f, hi + lo, max (0.f, 2.f - hi - lo));
    const Expr saturation = (hi - lo) / (1e-5f + range);
    const Expr tone = (1.f + 2.f * abs (lightness - .5f)) * (1.f - bias);
    const Expr weight
        = clamp ((1.f - 1.5f * saturation + tone) / (2.f - bias), 0.f, 1.f);

    const Expr delta = mux (
        c, { r - .5f * (g + b), g - .5f * (b + r), b - .5f * (r + g), 0.f });
    const Expr value = input (x, y, c);
    output (x, y, c)
        = select (c == 3 || strength <= 0.f, value,
                  clamp (value + strength * weight * delta, 0.f, 1.f));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Velvia, dt_velvia)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
