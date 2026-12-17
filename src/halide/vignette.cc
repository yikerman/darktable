/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

#include <array>

namespace
{
using namespace Halide;

// seed TEA from image coordinates so a window has the same noise as a full render
static Expr _noise(Expr x, Expr y)
{
  Expr a = cast<uint32_t>(x), b = cast<uint32_t>(y);
  uint32_t sum = 0;
  for(int i = 0; i < 8; i++)
  {
    sum += 0x9e3779b9u;
    a += ((b << 4) + Expr(0xa341316cu)) ^ (b + Expr(sum)) ^ ((b >> 5) + Expr(0xc8013ea4u));
    b += ((a << 4) + Expr(0xad90777du)) ^ (a + Expr(sum)) ^ ((a >> 5) + Expr(0x7e95761eu));
  }
  const Expr u = cast<float>(a) * 0x1p-32f;
  return select(u < .5f, sqrt(2.f * u) - 1.f, 1.f - sqrt(2.f * (1.f - u)));
}

class Vignette : public Generator<Vignette>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> xscale{ "xscale" }, yscale{ "yscale" }, cx{ "cx" }, cy{ "cy" };
  Input<float> exponent{ "exponent" }, inverse{ "inverse" }, radius{ "radius" }, falloff{ "falloff" };
  Input<float> brightness{ "brightness" }, saturation{ "saturation" }, dither{ "dither" };
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr dx = abs(x * xscale - cx), dy = abs(y * yscale - cy);
    const Expr distance = pow(pow(dx, exponent) + pow(dy, exponent), inverse);
    const Expr t = (distance - radius) / falloff;
    const Expr weight = select(t >= 1.f, 1.f, t <= 0.f, 0.f, .5f - .5f * cos(3.14159265f * t));
    const Expr noise = select(dither != 0.f && t > 0.f && t < 1.f, dither * _noise(x, y), 0.f);

    const Expr change = weight * brightness;
    std::array<Expr, 4> adjusted;
    for(int k = 0; k < 4; k++)
    {
      const Expr v = input(x, y, k);
      const Expr value = select(brightness < 0.f, v * (1.f + change), v + change) + noise;
      adjusted[k] = select(unbound != 0, value, clamp(value, 0.f, 1.f));
    }
    const Expr mean = (adjusted[0] + adjusted[1] + adjusted[2]) * (1.f / 3.f);
    const Expr value = mux(c, { adjusted[0], adjusted[1], adjusted[2], adjusted[3] });
    const Expr result = value + (value - mean) * weight * saturation;
    output(x, y, c) = select(weight > 0.f, select(unbound != 0, result, clamp(result, 0.f, 1.f)),
                             input(x, y, c));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Vignette, dt_vignette)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
