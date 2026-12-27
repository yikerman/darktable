/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "noise.h"
#include "pointwise.h"

#include <array>

namespace
{
using namespace Halide;

class Vignette : public Generator<Vignette>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> left{ "left" }, top{ "top" };
  Input<float> xaxis{ "xaxis" }, yaxis{ "yaxis" }, cx{ "cx" }, cy{ "cy" };
  Input<float> exponent{ "exponent" }, inverse{ "inverse" },
      radius{ "radius" }, falloff{ "falloff" };
  Input<float> brightness{ "brightness" }, saturation{ "saturation" },
      dither{ "dither" };
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // keep the larger base at one so near-rectangular shapes cannot
    // overflow or underflow their distance through the large exponent
    const Expr limit = radius + falloff;
    const Expr dx = min (abs (x - left - cx) / max (xaxis, FLT_MIN), limit);
    const Expr dy = min (abs (y - top - cy) / max (yaxis, FLT_MIN), limit);
    const Expr major = max (dx, dy), minor = min (dx, dy);
    const Expr distance
        = major
          * pow (1.f + pow (minor / max (major, FLT_MIN), exponent), inverse);
    const Expr t = (distance - radius) / falloff;
    const Expr feather = sin (1.57079633f * t);
    const Expr weight = select (distance <= radius, 0.f, distance >= limit,
                                1.f, feather * feather);
    const Expr noise
        = select (dither != 0.f && distance > radius && distance < limit,
                  dither * dt::tea_noise (x, y), 0.f);

    const Expr change = weight * brightness;
    std::array<Expr, 3> adjusted;
    for (int k = 0; k < 3; k++)
      {
        const Expr v = input (x, y, k);
        const Expr value
            = select (brightness < 0.f, v * (1.f + change), v + change)
              + noise;
        adjusted[k] = select (unbound != 0, value, clamp (value, 0.f, 1.f));
      }
    const Expr mean = (adjusted[0] + adjusted[1] + adjusted[2]) * (1.f / 3.f);
    const Expr value
        = mux (c, { adjusted[0], adjusted[1], adjusted[2], input (x, y, 3) });
    const Expr result = value + (value - mean) * weight * saturation;
    // the reference clips only when the float cosine rounds below one
    // so (1 - cos) / 2 must exceed a quarter of the spacing below one
    output (x, y, c)
        = select (c < 3 && weight > 0x1p-26f,
                  select (unbound != 0, result, clamp (result, 0.f, 1.f)),
                  input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Vignette, dt_vignette)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
