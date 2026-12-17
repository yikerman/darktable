/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

#include <cmath>

namespace
{
using namespace Halide;

using dt::RGB;

template<bool PreserveColor>
class Filmic : public Generator<Filmic<PreserveColor>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> table{ "table" };
  GeneratorInput<float[9]> to_rgb{ "to_rgb" }, to_xyz{ "to_xyz" };
  GeneratorInput<float> grey{ "grey" }, black{ "black" }, range{ "range" };
  GeneratorInput<float> saturation{ "saturation" }, power{ "power" };
  GeneratorInput<float> center{ "center" }, variance{ "variance" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  Expr encode(Expr value) const
  {
    constexpr float noise = 0x1p-16f;
    const Expr ratio = value / grey;
    const Expr stops = log(max(ratio, noise)) / std::log(2.f);
    return select(ratio > noise, clamp((stops - black) / range, 0.f, 1.f), noise);
  }

  static Expr index(Expr value)
  {
    return cast<int>(clamp(value * 65536.f, 0.f, 65535.f));
  }

  void generate()
  {
    Var x, y, c;
    table.dim(0).set_bounds(0, 65536);
    const RGB xyz = dt::lab_to_xyz({ input(x, y, 0), input(x, y, 1), input(x, y, 2) });
    RGB rgb = dt::transform(to_rgb, xyz);
    for(auto &v : rgb)
      v = select(saturation == 1.f, v, xyz[1] + saturation * (v - xyz[1]));

    Expr bin, luma;
    if constexpr(PreserveColor)
    {
      const Expr peak = max(rgb[0], rgb[1], rgb[2]);
      bin = index(encode(peak));
      luma = table(bin);
      for(auto &v : rgb) v = select(peak == 0.f, 0.f, v / peak * luma);
    }
    else
    {
      for(auto &v : rgb) v = encode(v);
      bin = index(dt::transform(to_xyz, rgb)[1]);
      for(auto &v : rgb) v = table(index(v));
      luma = dt::transform(to_xyz, rgb)[1];
    }

    // evaluate the saturation window on the same grid as the filmic curve
    const Expr distance = center - bin / 65536.f;
    const Expr weight = select(variance != 0.f, exp(-.5f * distance * distance / variance), 0.f);
    for(auto &v : rgb)
      v = pow(clamp(luma + weight * (v - luma), 0.f, 1.f), power);
    const RGB result = dt::xyz_to_lab(dt::transform(to_xyz, rgb));
    output(x, y, c) = mux(c, { result[0], result[1], result[2], 0.f });
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Filmic<false>, dt_filmic_channels)
HALIDE_REGISTER_GENERATOR(Filmic<true>, dt_filmic_ratio)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
