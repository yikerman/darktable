/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <Halide.h>

namespace
{
using namespace Halide;

void
_schedule (Target target, GeneratorOutput<Buffer<float, 3>> &out, Var x, Var y,
           Var c)
{
  out.dim (2).set_bounds (0, 1).set_stride (1);
  out.bound (c, 0, 1).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      out.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    out.vectorize (x, target.natural_vector_size<float> (),
                   TailStrategy::GuardWithIf)
        .parallel (y);
}

class Ellipse : public Generator<Ellipse>
{
public:
  Input<float> cx{ "cx" }, cy{ "cy" }, a{ "a" }, b{ "b" },
      outer_a{ "outer_a" }, outer_b{ "outer_b" };
  Input<float> cosine{ "cosine" }, sine{ "sine" };
  Output<Buffer<float, 3>> out{ "out" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr u = (x - cx) * cosine + (y - cy) * sine;
    const Expr v = (y - cy) * cosine - (x - cx) * sine;
    const Expr inner = (u * u) / (a * a) + (v * v) / (b * b);
    const Expr outer
        = (u * u) / (outer_a * outer_a) + (v * v) / (outer_b * outer_b);
    // squared radial falloff between concentric ellipses
    // (masks/ellipse.c:1531)
    const Expr f = clamp ((1.f - outer) * inner / max (1e-20f, inner - outer),
                          0.f, 1.f);
    out (x, y, c) = select (inner <= 1.f, 1.f, f * f);
    _schedule (get_target (), out, x, y, c);
  }
};

class Gradient : public Generator<Gradient>
{
public:
  Input<float> cx{ "cx" }, cy{ "cy" }, cosine{ "cosine" }, sine{ "sine" },
      width{ "width" }, curve{ "curve" };
  Input<int> sigmoid{ "sigmoid" };
  Output<Buffer<float, 3>> out{ "out" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr u = (x - cx) * cosine + (y - cy) * sine;
    const Expr v = (x - cx) * sine - (y - cy) * cosine;
    const Expr d = (v - curve * u * u) / width;
    out (x, y, c)
        = clamp (.5f + .5f * select (sigmoid != 0, erf (d), d), 0.f, 1.f);
    _schedule (get_target (), out, x, y, c);
  }
};

class Stroke : public Generator<Stroke>
{
public:
  Input<Buffer<float, 2>> points{ "points" };
  Input<int> closed{ "closed" }, linear{ "linear" };
  Output<Buffer<float, 3>> out{ "out" };

  void
  generate ()
  {
    Var x, y, c;
    points.dim (0).set_bounds (0, 5);
    points.dim (1).set_min (0);
    RDom i (0, points.dim (1).extent () - 1);
    const Expr ax = points (0, i), ay = points (1, i), bx = points (0, i + 1),
               by = points (1, i + 1);
    const Expr dx = bx - ax, dy = by - ay;
    const Expr t = clamp (((x - ax) * dx + (y - ay) * dy)
                              / max (1e-20f, dx * dx + dy * dy),
                          0.f, 1.f);
    const Expr u = (x - ax) - t * dx, v = (y - ay) - t * dy;
    const auto at
        = [&] (int j) { return lerp (points (j, i), points (j, i + 1), t); };
    const Expr r = at (2), solid = r * at (3);
    const Expr distance = sqrt (u * u + v * v);
    const Expr falloff
        = clamp ((r - distance) / max (1e-12f, r - solid), 0.f, 1.f);
    const Expr brush = at (4)
                       * select (distance <= solid, 1.f, linear != 0, falloff,
                                 falloff * falloff);

    // half-open crossings count an on-ray vertex only once
    const Expr hit = ((ay > y) != (by > y))
                     && (((x - ax) * dy < (y - ay) * dx) == (dy > 0.f));
    Func fold;
    fold (x, y) = Tuple (0.f, 0);
    fold (x, y) = Tuple (max (fold (x, y)[0], brush),
                         fold (x, y)[1] ^ select (hit, 1, 0));
    out (x, y, c)
        = select (closed != 0 && fold (x, y)[1] != 0, 1.f, fold (x, y)[0]);

    out.dim (2).set_bounds (0, 1).set_stride (1);
    out.bound (c, 0, 1).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        out.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        fold.compute_at (out, xi);
      }
    else
      {
        const int lanes = get_target ().natural_vector_size<float> ();
        Var xi;
        out.split (x, x, xi, lanes, TailStrategy::GuardWithIf)
            .vectorize (xi)
            .parallel (y);
        fold.compute_at (out, x).vectorize (x, lanes,
                                            TailStrategy::GuardWithIf);
        fold.update ().vectorize (x, lanes, TailStrategy::GuardWithIf);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (Ellipse, dt_mask_ellipse)
HALIDE_REGISTER_GENERATOR (Gradient, dt_mask_gradient)
HALIDE_REGISTER_GENERATOR (Stroke, dt_mask_stroke)
