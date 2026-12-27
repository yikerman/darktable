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

class Lut3D : public Generator<Lut3D>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 4>> cube{ "cube" };
  Input<int> interpolation{ "interpolation" };
  Input<int> space{ "space" };
  Input<float[9]> to_lut{ "to_lut" }, to_work{ "to_work" };
  Output<Buffer<float, 3>> output{ "output" };

  Expr
  encode (Expr value)
  {
    const Expr x = clamp (value, 0.f, 1.f);
    return select (
        space == 0, dt::encode_srgb (x), space == 1,
        pow (x, 1.f / 2.19921875f), space == 2,
        select (x < .018f, 4.5f * x, 1.099f * pow (x, .45f) - .099f), x);
  }

  Expr
  decode (Expr value)
  {
    const Expr x = max (value, 0.f);
    // the highlight powers fit the shapers at .7, .8, .9 and 1
    // (common/iop_profile.c:338-344)
    return select (
        space == 0, select (x < 1.f, dt::decode_srgb (x), pow (x, 2.2601591f)),
        space == 1, pow (x, 2.19921875f), space == 2,
        select (x < .081f, x / 4.5f, x < 1.f,
                pow ((x + .099f) / 1.099f, 1.f / .45f), pow (x, 1.999605f)),
        value);
  }

  RGB
  interpolate (const RGB &rgb)
  {
    RGB lo, hi, delta;
    for (int i = 0; i < 3; i++)
      {
        const Expr last = cube.dim (i + 1).extent () - 1;
        // round before subtracting the cell index. Contraction can turn a tie
        // into a strict ordering and select a different pyramid face
        const Expr value = strict_float (clamp (rgb[i], 0.f, 1.f) * last);
        // upper endpoints belong to the last cell, with a fractional part of
        // one
        lo[i] = clamp (cast<int> (value), 0, max (0, last - 1));
        hi[i] = min (lo[i] + 1, last);
        delta[i] = value - lo[i];
      }
    const Expr r = delta[0], g = delta[1], b = delta[2];
    const Expr largest = max (r, g, b), smallest = min (r, g, b);
    const Expr middle = max (min (r, g), min (max (r, g), b));
    RGB result;
    for (int i = 0; i < 3; i++)
      {
        const Expr p000 = cube (i, lo[0], lo[1], lo[2]);
        const Expr p100 = cube (i, hi[0], lo[1], lo[2]);
        const Expr p010 = cube (i, lo[0], hi[1], lo[2]);
        const Expr p110 = cube (i, hi[0], hi[1], lo[2]);
        const Expr p001 = cube (i, lo[0], lo[1], hi[2]);
        const Expr p101 = cube (i, hi[0], lo[1], hi[2]);
        const Expr p011 = cube (i, lo[0], hi[1], hi[2]);
        const Expr p111 = cube (i, hi[0], hi[1], hi[2]);

        // tetrahedra follow the three axes in descending order of fractional
        // distance
        const Expr first
            = select (largest == r, p100, largest == g, p010, p001);
        const Expr second
            = select (smallest == r, p011, smallest == g, p101, p110);
        const Expr tetra = (1.f - largest) * p000 + (largest - middle) * first
                           + (middle - smallest) * second + smallest * p111;

        const Expr rg = lerp (lerp (p000, p100, r), lerp (p010, p110, r), g);
        const Expr trilinear = lerp (
            rg, lerp (lerp (p001, p101, r), lerp (p011, p111, r), g), b);
        // pyramid interpolation uses a bilinear face and the opposite corner
        const Expr gb = lerp (lerp (p000, p010, g), lerp (p001, p011, g), b);
        const Expr rb = lerp (lerp (p000, p100, r), lerp (p001, p101, r), b);
        const Expr pyramid
            = select (g > r && b > r, gb + (p111 - p011) * r, r > g && b > g,
                      rb + (p111 - p101) * g, rg + (p111 - p110) * b);
        result[i] = select (interpolation == 0, tetra, interpolation == 1,
                            trilinear, pyramid);
      }
    return result;
  }

  void
  generate ()
  {
    Var x, y, c;
    cube.dim (0).set_bounds (0, 3);
    for (int i = 1; i <= 3; i++)
      cube.dim (i).set_min (0);
    const RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    RGB values = dt::transform (to_lut, rgb);
    for (auto &v : values)
      v = encode (v);
    values = interpolate (values);
    for (auto &v : values)
      v = decode (v);
    const RGB result = dt::transform (to_work, values);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Lut3D, dt_lut3d)
