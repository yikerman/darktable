/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

class ToneCurveChannels : public Generator<ToneCurveChannels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>[3]> tables{ "tables" };
  Input<float[9]> right{ "right" };
  Input<float[6]> left{ "left" };
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  Expr chroma(Expr component, int channel)
  {
    const int r = 3 * channel, l = 3 * (channel - 1);
    const std::array<Expr, 3> high = { right[r], right[r+1], right[r+2] };
    const std::array<Expr, 3> low = { left[l], left[l+1], left[l+2] };
    const Expr value = (component + 128.f) / 256.f;
    const Expr index = cast<int>(clamp(value * 65536.f, 0.f, 65535.f));
    const Expr sample = tables[channel](index);
    // chroma uses the table at the endpoints and mirrors the low-side fit
    return select(unbound == 0, sample,
                  value > 1.f / high[0], dt::eval_exp(high, value),
                  value < 1.f - 1.f / low[0], dt::eval_exp(low, 1.f - value), sample);
  }

  void generate()
  {
    Var x, y, c;
    for(int i = 0; i < 3; i++) tables[i].dim(0).set_bounds(0, 65536);
    const Expr lightness = dt::curve(tables[0], right, input(x, y, 0) / 100.f, 1.f / right[0]);
    output(x, y, c) = mux(c, { lightness, chroma(input(x, y, 1), 1),
                               chroma(input(x, y, 2), 2), input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

template<bool XYZ>
class ToneCurveLinked : public Generator<ToneCurveLinked<XYZ>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> table{ "table" };
  GeneratorInput<float[3]> fit{ "fit" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    table.dim(0).set_bounds(0, 65536);
    const dt::RGB lab = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    const Expr end = 1.f / fit[0];
    dt::RGB result;
    if constexpr(XYZ)
    {
      dt::RGB xyz = dt::lab_to_xyz(lab);
      for(auto &v : xyz) v = dt::curve(table, fit, v, end);
      result = dt::xyz_to_lab(xyz);
    }
    else
    {
      const Expr value = lab[0] / 100.f;
      const Expr mapped = dt::curve(table, fit, value, end);
      const Expr ratio = select(value > .01f, mapped / lab[0], table(int(.01f * 65536)));
      result = { mapped, lab[1] * ratio, lab[2] * ratio };
    }
    output(x, y, c) = mux(c, { result[0], result[1], result[2], input(x, y, 3) });
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};

class ToneCurveRGB : public Generator<ToneCurveRGB>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> table{ "table" };
  Input<float[3]> fit{ "fit" };
  Input<float[9]> to_rgb{ "to_rgb" }, to_xyz{ "to_xyz" };
  dt::RGBNorm norm;
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    table.dim(0).set_bounds(0, 65536);
    const dt::RGB lab = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    dt::RGB rgb = dt::transform(to_rgb, dt::lab_to_xyz(lab));
    const Expr end = 1.f / fit[0];
    const Expr value = norm(rgb);
    const Expr ratio = select(value > 0.f, dt::curve(table, fit, value, end) / value, 1.f);
    for(auto &v : rgb)
      v = select(norm.method == 0, dt::curve(table, fit, v, end), v * ratio);
    const dt::RGB result = dt::xyz_to_lab(dt::transform(to_xyz, rgb));
    output(x, y, c) = mux(c, { result[0], result[1], result[2], input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ToneCurveChannels, dt_tonecurve_channels)
HALIDE_REGISTER_GENERATOR(ToneCurveLinked<false>, dt_tonecurve_lab)
HALIDE_REGISTER_GENERATOR(ToneCurveLinked<true>, dt_tonecurve_xyz)
HALIDE_REGISTER_GENERATOR(ToneCurveRGB, dt_tonecurve_rgb)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
