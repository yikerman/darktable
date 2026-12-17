/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using dt::RGB;

class ChannelMixer : public Generator<ChannelMixer>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> hsl{ "hsl" }, rgb{ "rgb" };
  Input<int> legacy{ "legacy" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const RGB src = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    RGB base, mix;
    for(int i = 0; i < 3; i++)
    {
      base[i] = select(legacy != 0, src[i], clamp(src[i], 0.f, 1.f));
      // version 1 clamps just the red contribution, version 2 clamps the sum
      const Expr red = hsl[i] * src[0];
      const Expr rest = hsl[3 + i] * src[1] + hsl[6 + i] * src[2];
      mix[i] = select(legacy != 0, clamp(red, 0.f, 1.f) + rest, clamp(red + rest, 0.f, 1.f));
    }

    const Expr active = mix[0] != 0.f || mix[1] != 0.f || mix[2] != 0.f;
    const RGB original = dt::rgb_to_hsl(base);
    for(int i = 0; i < 3; i++) mix[i] = select(mix[i] != 0.f, mix[i], original[i]);
    RGB adjusted = dt::hsl_to_rgb(mix[0], mix[1], mix[2]);
    for(int i = 0; i < 3; i++) adjusted[i] = select(active, adjusted[i], src[i]);

    RGB result = dt::transform(rgb, adjusted);
    for(auto &v : result) v = select(legacy != 0, clamp(v, 0.f, 1.f), max(v, 0.f));
    output(x, y, c) = mux(c, { result[0], result[1], result[2], input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ChannelMixer, dt_channelmixer)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
