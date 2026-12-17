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

static Expr _saturate(Expr value, Expr luma, Expr amount)
{
  return select(abs(amount - 1.f) > 1e-6f, luma + amount * (value - luma), value);
}

static Expr _encode_srgb(Expr value)
{
  return select(value <= .0031308f, 12.92f * value, 1.055f * pow(value, 1.f / 2.4f) - .055f);
}

static Expr _decode_srgb(Expr value)
{
  return select(value <= .04045f, value / 12.92f, pow((value + .055f) / 1.055f, 2.4f));
}

class ColorBalance : public Generator<ColorBalance>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> from_xyz{ "from_xyz" }, to_xyz{ "to_xyz" };
  Input<float[3]> slope{ "slope" }, offset{ "offset" }, power{ "power" };
  Input<float> saturation{ "saturation" }, saturation_out{ "saturation_out" };
  Input<float> contrast{ "contrast" }, grey{ "grey" };
  Input<int> legacy{ "legacy" }, lgg{ "lgg" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const dt::RGB xyz = dt::lab_to_xyz({ input(x, y, 0), input(x, y, 1), input(x, y, 2) });
    dt::RGB rgb = dt::transform(from_xyz, xyz);
    for(int k = 0; k < 3; k++)
    {
      const Expr v = _saturate(rgb[k], xyz[1], saturation);
      const Expr encoded = select(legacy != 0, _encode_srgb(v),
                                  lgg != 0, pow(max(v, 0.f), 1.f / 2.2f), v);
      const Expr adjusted = pow(max(encoded * slope[k] + offset[k], 0.f), power[k]);
      rgb[k] = select(legacy != 0, _decode_srgb(adjusted), adjusted);
    }

    const Expr Y = dt::transform(to_xyz, rgb)[1];
    for(auto &v : rgb)
    {
      v = _saturate(v, Y, saturation_out);
      v = select(abs(contrast - 1.f) > 1e-6f, grey * pow(max(v, 0.f) / grey, contrast), v);
    }
    const dt::RGB lab = dt::xyz_to_lab(dt::transform(to_xyz, rgb));
    output(x, y, c) = mux(c, { lab[0], lab[1], lab[2], 0.f });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorBalance, dt_colorbalance)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
