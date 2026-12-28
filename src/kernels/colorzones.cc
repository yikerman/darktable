/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "blend_color.h"
#include "curves.h"
#include "plane.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
constexpr float tau = 6.283185307179586f;
constexpr float max_chroma = 128.f * 1.414213562373095f;

Expr
_coordinate (const dt::RGB &lch, Expr axis, Expr smooth)
{
  return select (axis == 0, lch[0] / 100.f, axis == 1,
                 lch[1] / select (smooth, 128.f, max_chroma), lch[2]);
}

class ColorZones : public Generator<ColorZones>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>[3]> tables{ "tables" };
  Input<int> channel{ "channel" }, smooth{ "smooth" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    for (int i = 0; i < 3; ++i)
      tables[i].dim (0).set_bounds (0, 65536);
    const Expr a = input (x, y, 1), b = input (x, y, 2);
    const auto lch = dt::blend_lch ({ input (x, y, 0), a, b });
    const Expr v = _coordinate (lch, channel, smooth != 0);
    const Expr distance = 1.f - lch[1] / 128.f;
    const Expr weight
        = select (smooth != 0 && channel == 2, 1.f - distance * distance, 1.f);
    const Expr gain = 4.f * weight * (dt::lookup (tables[0], v) - .5f);
    const Expr lightness = dt::finite_curve (lch[0] * pow (2.f, gain));
    const Expr saturation = 2.f * dt::lookup (tables[1], v);
    // rotate the original vector directly so zero hue change is exact
    const Expr shift = weight * (dt::lookup (tables[2], v) - .5f);
    const Expr angle = tau * (shift - round (shift));
    const Expr cosine = cos (angle) * saturation,
               sine = sin (angle) * saturation;
    output (x, y, c) = mux (c, { select (lch[0] == 0.f, 0.f, lightness),
                                 a * cosine - b * sine, a * sine + b * cosine,
                                 input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class ColorZonesDisplay : public Generator<ColorZonesDisplay>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> table{ "table" };
  Input<int> channel{ "channel" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    table.dim (0).set_bounds (0, 65536);
    const auto lch = dt::blend_lch (
        { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const Expr v = _coordinate (lch, channel, cast<bool> (0));
    const Expr mask = min (4.f * abs (dt::lookup (table, v) - .5f), 1.f);
    output (x, y, c) = mask;
    dt::interleaved_rgba (input);
    dt::schedule_plane (get_target (), output, x, y, c);
  }
};

class ColorZonesGraph : public Generator<ColorZonesGraph>
{
public:
  Input<int> channel{ "channel" }, axis{ "axis" };
  Input<float> scale{ "scale" }, left{ "left" }, bottom{ "bottom" },
      factor{ "factor" }, picked_c{ "picked_c" }, picked_h{ "picked_h" };
  Output<Buffer<uint32_t, 2>> output{ "output" };

  void
  generate ()
  {
    Var x, y;
    constexpr std::array from_rec709{ .4360747f, .2225045f, .0139322f,
                                      .3850649f, .7168786f, .0971045f,
                                      .1430804f, .0606169f, .7141733f };
    constexpr std::array to_rec709{ 3.1338561f,  -.9787684f, .0719453f,
                                    -1.6168667f, 1.9161415f, -.2289914f,
                                    -.4906146f,  .0334540f,  1.4052427f };
    const auto blue = dt::blend_lch (dt::xyz_to_lab (dt::transform (
        from_rec709, { 0.f, dt::decode_srgb (.3f), dt::decode_srgb (.7f) })));
    const Expr chroma = select (picked_c < 0.f, blue[1], picked_c);
    const Expr hue = select (picked_c < 0.f, blue[2], picked_h);
    const Expr strip = output.dim (1).extent () == 1;
    const Expr u = (x + .5f) / 63.f * scale + left;
    const Expr v = (1.f - (y - .5f) / 35.f) * scale + bottom;
    Expr l = select (channel == 0, u * 100.f, 50.f);
    Expr c = select (channel == 1, chroma * 2.f * u, max_chroma * .5f)
             * select (strip, 1.f, factor);
    Expr h = select (channel == 2, x / 63.f * scale + left, hue);
    l = select (!strip && axis == 0, select (channel == 0, l * v, 100.f * v),
                l);
    c *= select (!strip && axis == 1, 2.f * v, 1.f);
    h += select (!strip && axis == 2, (1.f - y / 35.f) * scale + bottom + .5f,
                 0.f);
    const Expr clip = max (1.f, l / 100.f);
    c *= clip * clip * clip;
    const auto rgb = dt::transform (
        to_rec709,
        dt::lab_to_xyz ({ l, c * cos (tau * h), c * sin (tau * h) }));
    const auto code = [] (Expr value)
      {
        return cast<uint32_t> (
            clamp (dt::encode_srgb (value), 0.f, 1.f) * 255.f + .5f);
      };
    output (x, y)
        = (code (rgb[0]) << 16) | (code (rgb[1]) << 8) | code (rgb[2]);
    output.bound (x, 0, 64).vectorize (x, 8);
  }
};
}

HALIDE_REGISTER_GENERATOR (ColorZones, dt_colorzones)
HALIDE_REGISTER_GENERATOR (ColorZonesDisplay, dt_colorzones_display)
HALIDE_REGISTER_GENERATOR (ColorZonesGraph, dt_colorzones_graph)
