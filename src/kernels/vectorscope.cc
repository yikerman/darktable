/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "hdr.h"
#include "jzazbz.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using dt::RGB;

Expr
_density (Expr count, Expr scale)
{
  // the reference scopes use the HLG opto-electronic transfer as a display LUT
  const Expr v
      = floor (min (1.f, cast<float> (count) * scale) * 65535.f) / 65535.f;
  const Expr signal
      = select (v <= DT_HDR_HLG_SCENE_KNEE, sqrt (3.f * v),
                DT_HDR_HLG_A * log (12.f * v - DT_HDR_HLG_B) + DT_HDR_HLG_C);
  // the HLG profile uses a black lift of .04 (common/colorspaces.c:359-382)
  return saturating_cast<uint8_t> (255.f * (signal - .04f) / .96f);
}

class Wave : public Generator<Wave>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> step{ "step" }, vertical{ "vertical" };
  Input<float> top{ "top" };
  Output<Buffer<uint8_t, 3>> output{ "output" };

  void
  generate ()
  {
    dt::interleaved_rgba (input);
    const Expr w = input.dim (0).extent (), h = input.dim (1).extent ();
    const Expr transpose = vertical != 0;
    const Expr n = select (transpose, output.dim (1).extent (),
                           output.dim (0).extent ());
    const Expr levels = select (transpose, output.dim (0).extent (),
                                output.dim (1).extent ());
    Var x, y, c;
    Func counts;
    counts (x, y, c) = 0;
    RDom r (0, w, 0, h);
    const Expr sample
        = input (r.x + input.dim (0).min (), r.y + input.dim (1).min (), c);
    const Expr bin = clamp (select (transpose, r.y, r.x) / step, 0, n - 1);
    const Expr tone
        = cast<int> (ceil (clamp (sample * top, 0.f, 1.f) * (levels - 1)));
    counts (select (transpose, tone, bin), select (transpose, bin, tone), c)
        += 1;
    output (x, y, c) = _density (
        counts (x, y, c), levels / (40.f * select (transpose, w, h) * step));
    for (int i = 0; i < 3; ++i)
      output.dim (i).set_min (0);
    output.dim (2).set_extent (3);
    counts.compute_root ().parallel (c);
    counts.update ().parallel (c);
    output.vectorize (x, 8, TailStrategy::GuardWithIf).parallel (c);
  }
};

class Average : public Generator<Average>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr a = 2 * x + input.dim (0).min (),
               b = 2 * y + input.dim (1).min ();
    // the scope averages codes before the transfer curve (vectorscope.c:565)
    output (x, y, c) = .25f
                       * (input (a, b, c) + input (a, b + 1, c)
                          + input (a + 1, b, c) + input (a + 1, b + 1, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class HueRing : public Generator<HueRing>
{
public:
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const RGB v = dt::hue_to_rgb (x / cast<float> (output.dim (0).extent ()),
                                  0.f, 1.f);
    output (x, y, c) = mux (c, { v[0], v[1], v[2], 1.f });
    dt::interleaved_rgba (output);
    output.unroll (c);
  }
};

class Coordinates : public Generator<Coordinates>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> ryb{ "ryb" };
  Input<int> space{ "space" };
  Input<float[9]> to_xyz{ "to_xyz" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::interleaved_rgba (input);
    const RGB v{ input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const RGB xyz = dt::transform (to_xyz, v);
    const auto [X, Y, Z] = xyz;
    const Expr d = X + 15.f * Y + 3.f * Z;
    const Expr L = dt::xyz_to_lab (xyz)[0] * 13.f;
    const Expr u = select (d == 0.f, 0.f, L * (4.f * X / d - .209159146f));
    const Expr b = select (d == 0.f, 0.f, L * (9.f * Y / d - .488075321f));
    const RGB jab = dt::xyz_to_jzazbz (dt::xyz_d50_to_d65 (xyz));
    const auto [h, s, value] = dt::rgb_to_hsv (v);
    ryb.dim (0).set_min (0);
    const Expr last = ryb.dim (0).extent () - 1;
    const Expr index = clamp (h * last, 0.f, cast<float> (last));
    const Expr i = cast<int> (index);
    const Expr angle
        = 6.283185307f * lerp (ryb (i), ryb (min (i + 1, last)), index - i);
    const Expr radius = .01f * s * value;
    output (x, y, c)
        = select (space == 0, select (c == 0, u, b), space == 1,
                  select (c == 0, jab[1], jab[2]),
                  radius * select (c == 0, cos (angle), sin (angle)));
    output.dim (2).set_bounds (0, 2);
    output.unroll (c).vectorize (x, 8, TailStrategy::GuardWithIf).parallel (y);
    output.specialize (space == 0);
    output.specialize (space == 1);
  }
};

class Vectorscope : public Generator<Vectorscope>
{
public:
  Input<Buffer<float, 3>> coordinates{ "coordinates" };
  Input<float> radius{ "radius" }, gain{ "gain" };
  Input<int> logarithmic{ "logarithmic" };
  Output<Buffer<uint8_t, 2>> output{ "output" };

  void
  generate ()
  {
    Var x, y;
    const Expr size = output.dim (0).extent ();
    output.dim (0).set_min (0);
    output.dim (1).set_bounds (0, size);
    RDom r (0, coordinates.dim (0).extent (), 0,
            coordinates.dim (1).extent ());
    const Expr a = coordinates (r.x, r.y, 0), b = coordinates (r.x, r.y, 1);
    const Expr h = sqrt (a * a + b * b);
    const Expr scale = select (
        logarithmic != 0 && h > 0.f,
        log (1.f + 29.f * h / radius) / (log (Expr (30.f)) * h), 1.f / radius);
    const Expr i = cast<int> ((size - 1) * (.5f * a * scale + .5f));
    const Expr j = cast<int> ((size - 1) * (.5f * b * scale + .5f));
    Func counts;
    counts (x, y) = 0;
    counts (clamp (i, 0, size - 1), clamp (j, 0, size - 1))
        += select (i >= 0 && i < size && j >= 0 && j < size, 1, 0);
    counts.compute_root ();
    output (x, y) = _density (counts (x, y), gain);
    output.vectorize (x, 8, TailStrategy::GuardWithIf).parallel (y);
  }
};
}

HALIDE_REGISTER_GENERATOR (Wave, dt_scope_wave)
HALIDE_REGISTER_GENERATOR (Average, dt_scope_average)
HALIDE_REGISTER_GENERATOR (HueRing, dt_scope_ring)
HALIDE_REGISTER_GENERATOR (Coordinates, dt_scope_coordinates)
HALIDE_REGISTER_GENERATOR (Vectorscope, dt_vectorscope)
