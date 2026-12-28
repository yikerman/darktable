/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "denoise.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

void
_schedule (const Target &target, GeneratorInput<Buffer<float, 3>> &input,
           GeneratorOutput<Buffer<float, 3>> &output, Func distance,
           Func vertical, Func weight, Func accum, Var x, Var y, Var c, RDom p)
{
  dt::interleaved_rgba (input);
  dt::interleaved_rgba (output);
  output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
  Var xi, yi;
  accum.compute_at (output, x);
  weight.compute_at (accum, p);
  vertical.compute_at (accum, p);
  if (target.has_gpu_feature ())
    {
      output.gpu_tile (x, y, xi, yi, 8, 8, TailStrategy::GuardWithIf);
      accum.bound_extent (x, 8).bound_extent (y, 8).gpu_threads (x, y);
      accum.update ().reorder (x, y, p).gpu_threads (x, y);
      for (Func f : { vertical, weight })
        f.tile (x, y, xi, yi, 8, 8, TailStrategy::GuardWithIf)
            .gpu_threads (xi, yi);
    }
  else
    {
      const int lanes = target.natural_vector_size<float> ();
      output.tile (x, y, xi, yi, 64, 32, TailStrategy::GuardWithIf)
          .parallel (y)
          .vectorize (xi, lanes);
      accum.vectorize (x, lanes, TailStrategy::GuardWithIf);
      accum.update ().reorder (x, y, p).vectorize (x, lanes,
                                                   TailStrategy::GuardWithIf);
      distance.compute_at (accum, p).vectorize (x, lanes,
                                                TailStrategy::GuardWithIf);
      vertical.vectorize (x, lanes, TailStrategy::GuardWithIf);
      weight.vectorize (x, lanes, TailStrategy::GuardWithIf);
    }
}

Func
_mirror (GeneratorInput<Buffer<float, 3>> &input)
{
  // mirror_interior needs a nonzero period even for a singleton axis
  return BoundaryConditions::mirror_interior (
      BoundaryConditions::repeat_edge (input),
      { { input.dim (0).min (), max (2, input.dim (0).extent ()) },
        { input.dim (1).min (), max (2, input.dim (1).extent ()) } });
}

Expr
_patch (Func distance, Func vertical, Expr radius, Var x, Var y, Var q)
{
  RDom r (-radius, 2 * radius + 1);
  vertical (x, y, q) = sum (distance (x, y + r, q));
  return sum (vertical (x + r, y, q));
}

class Nlmeans : public Generator<Nlmeans>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> patch_radius{ "patch_radius" }, search_radius{ "search_radius" },
      reach{ "reach" };
  Input<float> scale{ "scale" }, sharpness{ "sharpness" }, luma{ "luma" },
      chroma{ "chroma" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c, q;
    const Func src = _mirror (input);
    const Expr side = 2 * search_radius + 1;
    const Expr dx = clamp (cast<int> ((q % side - search_radius) * scale),
                           -reach, reach);
    const Expr dy
        = clamp (cast<int> ((q / side - search_radius) * scale), -reach, 0);
    Func distance, vertical, weight, accum;
    constexpr float n_l = 1.f / 120, n_c = 1.f / 512;
    Expr squared = 0.f;
    for (int i = 0; i < 3; ++i)
      {
        const Expr delta = src (x + dx, y + dy, i) - src (x, y, i);
        squared += delta * delta * (i ? n_c * n_c : n_l * n_l);
      }
    distance (x, y, q) = squared;
    const Expr patch = _patch (distance, vertical, patch_radius, x, y, q);
    weight (x, y, q) = dt::denoise_weight (patch * sharpness);

    // compare each unordered pair once, since reversing it only translates
    // both patches in the mirror-extended image
    RDom p (0, (side * side - 1) / 2);
    const Expr u = substitute (q, p.x, dx), v = substitute (q, p.x, dy);
    const Expr plus = weight (x, y, p), minus = weight (x - u, y - v, p);
    // accumulate changes around the center to keep constant areas exact
    const auto change = [&] (int i)
      {
        const Expr center = src (x, y, i);
        return plus * (src (x + u, y + v, i) - center)
               + minus * (src (x - u, y - v, i) - center);
      };
    accum (x, y) = Tuple (0.f, 0.f, 0.f, 1.f);
    accum (x, y)
        = Tuple (accum (x, y)[0] + change (0), accum (x, y)[1] + change (1),
                 accum (x, y)[2] + change (2), accum (x, y)[3] + plus + minus);
    const Expr original = input (x, y, c);
    const Expr correction
        = mux (c, { accum (x, y)[0], accum (x, y)[1], accum (x, y)[2] })
          / accum (x, y)[3];
    output (x, y, c)
        = select (c == 3, original,
                  original + select (c == 0, luma, chroma) * correction);

    const Target target = get_target ();
    _schedule (target, input, output, distance, vertical, weight, accum, x, y,
               c, p);
  }
};

class Profiled : public Generator<Profiled>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<int, 1>> offsets{ "offsets" };
  Input<int> radius{ "radius" };
  Input<float> sharpness{ "sharpness" }, center{ "center" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c, q;
    offsets.dim (0).set_min (0);
    const Func src = _mirror (input);
    const Expr u = x + offsets (2 * q), v = y + offsets (2 * q + 1);
    Func distance, vertical, weight, accum;
    Expr squared = 0.f;
    for (int i = 0; i < 3; ++i)
      {
        const Expr delta = src (u, v, i) - src (x, y, i);
        squared += delta * delta;
      }
    distance (x, y, q) = squared;
    const Expr patch = _patch (distance, vertical, radius, x, y, q);
    const Expr side = 2 * radius + 1;
    const Expr biased
        = (patch + center * side * side * distance (x, y, q)) / (1.f + center);
    weight (x, y, q)
        = dt::denoise_weight (max (0.f, biased * sharpness - 2.f));

    RDom p (0, offsets.dim (0).extent () / 2);
    const Expr w = weight (x, y, p);
    // the accumulator covers whole GPU blocks, including the last partial
    // block. its center and neighbors need the same boundary rule
    const auto change = [&] (int i)
      {
        return w
               * (src (substitute (q, p.x, u), substitute (q, p.x, v), i)
                  - src (x, y, i));
      };
    accum (x, y) = Tuple (0.f, 0.f, 0.f, 0.f);
    accum (x, y)
        = Tuple (accum (x, y)[0] + change (0), accum (x, y)[1] + change (1),
                 accum (x, y)[2] + change (2), accum (x, y)[3] + w);
    output (x, y, c)
        = input (x, y, c)
          + mux (c, { accum (x, y)[0], accum (x, y)[1], accum (x, y)[2], 0.f })
                / accum (x, y)[3];
    _schedule (get_target (), input, output, distance, vertical, weight, accum,
               x, y, c, p);
  }
};
}

HALIDE_REGISTER_GENERATOR (Nlmeans, dt_nlmeans)
HALIDE_REGISTER_GENERATOR (Profiled, dt_nlmeans_profiled)
