/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/color.h"
#include "kernels/pointwise.h"

namespace
{
using namespace Halide;

// a patch is a convex quadrilateral. its mean in linear RGB maps to
// the mean in XYZ, including when an edge is vertical or horizontal
class Sample : public Generator<Sample>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[8]> corners{ "corners" };
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    dt::interleaved_rgba (input);
    RDom r (input.dim (0).min (), input.dim (0).extent (),
            input.dim (1).min (), input.dim (1).extent ());
    Expr inside = cast<bool> (1);
    for (int i = 0; i < 8; i += 2)
      {
        const int j = (i + 2) % 8;
        const Expr dx = corners[j] - corners[i],
                   dy = corners[j + 1] - corners[i + 1];
        inside = inside
                 && dx * (r.y + .5f - corners[i + 1])
                        >= dy * (r.x + .5f - corners[i]);
      }
    Func sum;
    sum () = Tuple (cast<double> (0), cast<double> (0), cast<double> (0), 0);
    const auto term = [&] (int c)
      {
        return sum ()[c]
               + cast<double> (select (inside, input (r.x, r.y, c), 0.f));
      };
    sum () = Tuple (term (0), term (1), term (2),
                    sum ()[3] + select (inside, 1, 0));
    const auto average
        = [&] (int c) { return cast<float> (sum ()[c] / max (1, sum ()[3])); };
    const dt::RGB rgb{ average (0), average (1), average (2) };
    const auto lab = dt::xyz_to_lab (dt::transform (matrix, rgb));
    Var c;
    output (c) = mux (c, { lab[0], lab[1], lab[2], cast<float> (sum ()[3]) });
    sum.compute_root ();
    output.bound (c, 0, 4).unroll (c);
  }
};

Expr
_square (Expr x)
{
  return x * x;
}

// CIEDE2000, Sharma, Wu and Dalal (2005), equations 2-22, unit weights
Expr
_de2000 (const dt::RGB &a, const dt::RGB &b)
{
  constexpr float pi = 3.14159265359f, deg = pi / 180;
  const auto chroma
      = [] (Expr x, Expr y) { return sqrt (_square (x) + _square (y)); };
  const auto factor = [] (Expr c)
    {
      const Expr p = pow (c / 25.f, 7);
      return sqrt (p / (1 + p));
    };
  const Expr ca = chroma (a[1], a[2]), cb = chroma (b[1], b[2]);
  const Expr gain = 1.5f - .5f * factor (.5f * (ca + cb));
  const Expr ax = gain * a[1], bx = gain * b[1];
  const Expr u = chroma (ax, a[2]), v = chroma (bx, b[2]);
  const auto hue = [] (Expr x, Expr y)
    {
      const Expr h = atan2 (y, x);
      return select (x == 0.f && y == 0.f, 0.f, h < 0, h + 2 * pi, h);
    };
  const Expr h1 = hue (ax, a[2]), h2 = hue (bx, b[2]), one_gray = u * v == 0.f;
  const Expr dh = select (one_gray, 0.f, h2 - h1 > pi, h2 - h1 - 2 * pi,
                          h2 - h1 < -pi, h2 - h1 + 2 * pi, h2 - h1);
  const Expr h
      = select (one_gray, h1 + h2, abs (h2 - h1) <= pi, .5f * (h1 + h2),
                .5f * (h1 + h2) + select (h1 + h2 < 2 * pi, pi, -pi));
  const Expr t = 1 - .17f * cos (h - 30 * deg) + .24f * cos (2 * h)
                 + .32f * cos (3 * h + 6 * deg) - .2f * cos (4 * h - 63 * deg);
  const Expr c = .5f * (u + v), light = _square (.5f * (a[0] + b[0]) - 50.f);
  const Expr dl = (b[0] - a[0]) / (1 + .015f * light / sqrt (20 + light));
  const Expr dc = (v - u) / (1 + .045f * c);
  const Expr dH = 2 * sqrt (u * v) * sin (.5f * dh) / (1 + .015f * c * t);
  const Expr angle = 60 * deg * exp (-_square ((h - 275 * deg) / (25 * deg)));
  return sqrt (_square (dl) + _square (dc) + _square (dH)
               - 2 * factor (c) * sin (angle) * dc * dH);
}

class Compare : public Generator<Compare>
{
public:
  Input<Buffer<float, 3>> source{ "source" }, reference{ "reference" };
  Input<Buffer<float, 2>> curve{ "curve" };
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<float, 2>> output{ "output" };

  void
  generate ()
  {
    Var i, c;
    dt::interleaved_rgba (source);
    dt::interleaved_rgba (reference);
    curve.dim (0).set_bounds (0, 2);
    curve.dim (1).set_min (0);
    auto xyz = dt::lab_to_xyz (
        { source (i, 0, 0), source (i, 0, 1), source (i, 0, 2) });
    const Expr y = xyz[1];
    RDom j (0, curve.dim (1).extent () - 1);
    Func mapped;
    mapped (i) = y;
    const Expr t = (y - curve (0, j)) / (curve (0, j + 1) - curve (0, j));
    mapped (i) = select (y >= curve (0, j) && y <= curve (0, j + 1),
                         lerp (curve (1, j), curve (1, j + 1), t), mapped (i));
    // as an rgb curve that keeps colors by their luminance
    for (auto &light : xyz)
      light *= select (y > 0.f, mapped (i) / y, 1.f);
    const dt::RGB a = dt::xyz_to_lab (xyz);
    const dt::RGB b{ reference (i, 0, 0), reference (i, 0, 1),
                     reference (i, 0, 2) };
    const Expr de = sqrt (_square (a[0] - b[0]) + _square (a[1] - b[1])
                          + _square (a[2] - b[2]));
    auto rgb = dt::transform (matrix, xyz);
    for (auto &v : rgb)
      v = clamp (dt::encode_srgb (v), 0.f, 1.f);
    output (c, i) = mux (c, { de, _de2000 (a, b), rgb[0], rgb[1], rgb[2] });
    output.bound (c, 0, 5).unroll (c);
    mapped.compute_at (output, i);
  }
};
}

HALIDE_REGISTER_GENERATOR (Sample, dt_chart_sample)
HALIDE_REGISTER_GENERATOR (Compare, dt_chart_compare)
