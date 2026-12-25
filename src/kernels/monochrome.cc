/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bilateral.h"
#include "color.h"
#include "fast_math.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

Expr
_response (Expr da, Expr db, Expr variance)
{
  return dt::approx_exp (-clamp ((da * da + db * db) / variance, 0.f, 1.f));
}

class Monochrome : public Generator<Monochrome>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> a{ "a" }, b{ "b" }, variance{ "variance" },
      highlights{ "highlights" };
  dt::Bilateral bilateral;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func filter;
    const Expr da = input (x, y, 1) - a, db = input (x, y, 2) - b;
    filter (x, y) = 100.f * _response (da, db, variance);

    const Expr delta = bilateral.detail (get_target (), input, filter, x, y);
    const Expr response = max (filter (x, y) + delta, 0.f);
    const Expr L = input (x, y, 0);
    const Expr u = clamp (L * .01f, 0.f, 1.f);
    const Expr low = u / .6f - 1.f, high = (1.f - u) / .4f;
    const Expr envelope
        = select (u < .6f, 1.f - low * low, high * high * (3.f - 2.f * high));
    const Expr amount = envelope + (1.f - envelope) * (1.f - highlights);
    const Expr mapped = lerp (L, L * response * .01f, amount);
    output (x, y, c) = mux (c, { mapped, 0.f, 0.f, input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class Swatch : public Generator<Swatch>
{
public:
  Input<float> a{ "a" }, b{ "b" }, size{ "size" };
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<uint32_t, 2>> output{ "output" };

  void
  generate ()
  {
    Var x, y;
    const Expr u = 256.f * (x / 7.f - .5f), v = 256.f * (.5f - y / 7.f);
    // the control exaggerates the falloff to make the filter center visible
    const Expr weight = _response (u - a, v - b, 1600.f * size * size);
    const auto rgb = dt::transform (
        matrix, dt::lab_to_xyz ({ 53.390011f * weight * weight, u, v }));
    auto code = [&] (Expr value)
      {
        return cast<uint32_t> (
            clamp (dt::encode_srgb (value), 0.f, 1.f) * 255.f + .5f);
      };
    output (x, y)
        = (code (rgb[0]) << 16) | (code (rgb[1]) << 8) | code (rgb[2]);
    output.bound (x, 0, 8).bound (y, 0, 8);
  }
};
}

HALIDE_REGISTER_GENERATOR (Monochrome, dt_monochrome)
HALIDE_REGISTER_GENERATOR (Swatch, dt_monochrome_swatch)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
