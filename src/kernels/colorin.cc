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

// a table ends where the brightest channel reaches one. above it, light keeps
// its color: a k times brighter color gives a k times brighter result
Expr
brightness (const dt::RGB &rgb)
{
  return max (1.f, max (rgb[0], rgb[1], rgb[2]));
}

class TableInput : public Generator<TableInput>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const dt::RGB rgb{ input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    output (x, y, c)
        = select (c < 3, input (x, y, c) / brightness (rgb), input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class TableOutput : public Generator<TableOutput>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, original{ "original" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const dt::RGB rgb{ original (x, y, 0), original (x, y, 1),
                       original (x, y, 2) };
    output (x, y, c) = select (c < 3, input (x, y, c) * brightness (rgb),
                               original (x, y, c));
    dt::interleaved_rgba (original);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

// DNG 1.7.1 p. 95. extend by odd symmetry for colors outside ProPhoto,
// where applying the positive-domain formula directly has a pole at -1
Expr
_hdr_encode (Expr x)
{
  return x * (1.f / 256.f + (255.f / 256.f) / (1.f + abs (x)));
}

Expr
_hdr_decode (Expr x)
{
  // rationalize the inverse near zero. f(x) f(256/x) = 1 lets the
  // square root use the same bounded argument above and below one
  const Expr v = abs (x), t = min (v, 1.f) / max (v, 1.f);
  const Expr a = 8.f * (1.f - t);
  const Expr factor = 16.f * (sqrt (a * a + t) + a);
  return x * select (v <= 1.f, 256.f / factor, factor);
}

// the hue and saturation map of a DNG profile (DNG 1.7.1, chapter 6)
class DngLook : public Generator<DngLook>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  // three corrections, by saturation, hue and value
  Input<Buffer<float, 4>> map{ "map" };
  Input<int> encoded{ "encoded" }, hdr{ "hdr" };
  // the map works in linear ProPhoto RGB
  Input<float[9]> to{ "to" }, from{ "from" };
  Output<Buffer<float, 3>> output{ "output" };

  dt::RGB
  lookup (const dt::RGB &hsv)
  {
    // hue wraps at one turn. saturation and value include both endpoints
    const Expr ns = map.dim (1).extent (), nh = map.dim (2).extent (),
               nv = map.dim (3).extent ();
    const Expr h = hsv[0] * nh, s = clamp (hsv[1], 0.f, 1.f) * (ns - 1);
    const Expr v = clamp (hsv[2], 0.f, 1.f) * (nv - 1);
    const Expr h0 = clamp (cast<int> (h), 0, nh - 1), h1 = (h0 + 1) % nh;
    const Expr s0 = clamp (cast<int> (s), 0, ns - 1),
               s1 = min (s0 + 1, ns - 1);
    const Expr v0 = clamp (cast<int> (v), 0, nv - 1),
               v1 = min (v0 + 1, nv - 1);
    dt::RGB correction;
    for (int k = 0; k < 3; k++)
      {
        const auto plane = [&] (Expr z)
          {
            return lerp (lerp (map (k, s0, h0, z), map (k, s1, h0, z), s - s0),
                         lerp (map (k, s0, h1, z), map (k, s1, h1, z), s - s0),
                         h - h0);
          };
        correction[k] = lerp (plane (v0), plane (v1), v - v0);
      }
    return correction;
  }

  void
  generate ()
  {
    map.dim (0).set_bounds (0, 3).set_stride (1);
    for (int i = 1; i < 4; i++)
      map.dim (i).set_min (0);

    Var x, y, c;
    const dt::RGB rgb = dt::transform (
        to, { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const Expr bright = brightness (rgb);
    dt::RGB inside;
    for (int k = 0; k < 3; k++)
      inside[k] = select (hdr != 0, _hdr_encode (rgb[k]), rgb[k] / bright);
    dt::RGB hsv = dt::rgb_to_hsv (inside);
    hsv[2] = select (encoded != 0, dt::encode_srgb (hsv[2]), hsv[2]);
    const dt::RGB correction = lookup (hsv);
    const Expr hue = hsv[0] + correction[0] / 360.f;
    const Expr value = hsv[2] * correction[2];
    // the map moves no color out of the space, and does not clip one that
    // is outside already
    dt::RGB mapped = dt::hsv_to_rgb (
        { hue - floor (hue), min (hsv[1] * correction[1], max (hsv[1], 1.f)),
          select (encoded != 0, dt::decode_srgb (value), value) });
    // without light there is no hue, see rgb_to_hsv()
    const Expr dark = max (rgb[0], rgb[1], rgb[2]) <= 1e-6f;
    for (int k = 0; k < 3; k++)
      mapped[k] = select (dark, rgb[k], hdr != 0, _hdr_decode (mapped[k]),
                          mapped[k] * bright);
    const dt::RGB result = dt::transform (from, mapped);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (TableInput, dt_table_input)
HALIDE_REGISTER_GENERATOR (TableOutput, dt_table_output)
HALIDE_REGISTER_GENERATOR (DngLook, dt_dng_look)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
