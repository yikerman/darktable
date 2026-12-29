/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/masks/channel.h"
#include "jzazbz.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using dt::mask_channel;
using dt::RGB;

RGB
_normalized (RGB v)
{
  const Expr factor = .75f / max (v[0], v[1], v[2]);
  for (auto &lane : v)
    lane *= factor;
  return v;
}

// device tones from iop/gamma.c:119-239
RGB
_color (Expr component, Expr v)
{
  constexpr std::array d50{ 3.1338561f,  -.9787684f, .0719453f,
                            -1.6168667f, 1.9161415f, -.2289914f,
                            -.4906146f,  .0334540f,  1.4052427f };
  constexpr std::array d65{ 3.2404542f,  -.9692660f, .0556434f,
                            -1.5371385f, 1.8760108f, -.2040259f,
                            -.4985314f,  .0415560f,  1.0572252f };
  const Expr angle = v * 6.283185307179586f;
  const Expr x = cos (angle), y = sin (angle);
  const auto is = [&] (mask_channel c) { return component == int (c); };
  const Expr a = clamp (256.f * v - 128.f, -56.f, 56.f);
  const Expr b = clamp (256.f * v - 128.f, -65.f, 65.f);
  const RGB lab{ select (is (mask_channel::lab_a), 79.f - a * (11.f / 56.f),
                         is (mask_channel::lab_b), 60.f + b * (2.f / 65.f),
                         65.f),
                 select (is (mask_channel::lab_a), a, is (mask_channel::lab_b),
                         0.f, 37.f * x),
                 select (is (mask_channel::lab_b), b, is (mask_channel::lab_a),
                         0.f, 37.f * y) };
  const auto tint = _normalized (dt::transform (d50, dt::lab_to_xyz (lab)));
  const auto hue = _normalized (
      dt::transform (d65, dt::jzazbz_to_xyz ({ .011f, .01f * x, .01f * y })));
  const auto hsl = dt::hsl_to_rgb (v, .5f, .5f);
  RGB result;
  for (int i = 0; i < 3; ++i)
    result[i] = select (is (mask_channel::red), i == 0 ? v : Expr (0.f),
                        is (mask_channel::green), i == 1 ? v : Expr (0.f),
                        is (mask_channel::blue), i == 2 ? v : Expr (0.f),
                        is (mask_channel::hue), hsl[i], is (mask_channel::hz),
                        hue[i],
                        is (mask_channel::lab_a) || is (mask_channel::lab_b)
                            || is (mask_channel::lab_hue),
                        tint[i],
                        is (mask_channel::cz) || is (mask_channel::chroma)
                            || is (mask_channel::saturation),
                        i == 1 ? .5f * (1.f - v) : Expr (.5f), v);
  return result;
}

class MaskDisplay : public Generator<MaskDisplay>
{
public:
  Input<Buffer<float, 3>> codes{ "codes" }, plane{ "plane" },
      channel{ "channel" };
  Input<int> overlay{ "overlay" }, component{ "component" }, color{ "color" };
  Input<float> mix{ "mix" }, scale{ "scale" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr a = select (overlay != 0, scale * plane (x, y, 0), 0.f);
    const Expr gray = .3f * codes (x, y, 0) + .59f * codes (x, y, 1)
                      + .11f * codes (x, y, 2);
    const Expr value = channel (x, y, 0);
    const auto is = [&] (mask_channel ch) { return component == int (ch); };
    const Expr v = clamp (
        select (is (mask_channel::lab_a) || is (mask_channel::lab_b),
                value + .5f, is (mask_channel::jz) || is (mask_channel::cz),
                100.f * value, value),
        0.f, 1.f);
    const auto tint = _color (component, v);
    const Expr base = select (component < 0, lerp (gray, a, mix), color != 0,
                              mux (c, { tint[0], tint[1], tint[2] }), v);
    output (x, y, c)
        = select (c == 3, 1.f,
                  lerp (dt::encode_srgb (base), select (c == 2, 0.f, 1.f), a));
    plane.dim (2).set_bounds (0, 1).set_stride (1);
    channel.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_rgba (get_target (), codes, output, x, y, c);
    output.specialize (component < 0);
  }
};

class MaskRange : public Generator<MaskRange>
{
public:
  Input<Buffer<float, 3>> channel{ "channel" };
  Output<Buffer<float, 1>> output{ "output" };
  void
  generate ()
  {
    Var c;
    RDom area (channel.dim (0).min (), channel.dim (0).extent (),
               channel.dim (1).min (), channel.dim (1).extent ());
    const Expr value = channel (area.x, area.y, 0);
    const Expr shifted = select (value < .5f, value + .5f, value - .5f);
    const Expr v = select (c < 2, value, shifted);
    output (c) = select (c % 2 == 0, minimum (area, v), maximum (area, v));
    channel.dim (2).set_bounds (0, 1).set_stride (1);
    output.bound (c, 0, 4).unroll (c);
  }
};
}
HALIDE_REGISTER_GENERATOR (MaskDisplay, dt_mask_display)
HALIDE_REGISTER_GENERATOR (MaskRange, dt_mask_range)
