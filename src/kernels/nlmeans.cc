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
    // mirror_interior needs a nonzero period even for a singleton axis
    const Func src = BoundaryConditions::mirror_interior (
        BoundaryConditions::repeat_edge (input),
        { { input.dim (0).min (), max (2, input.dim (0).extent ()) },
          { input.dim (1).min (), max (2, input.dim (1).extent ()) } });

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
    RDom r (-patch_radius, 2 * patch_radius + 1);
    vertical (x, y, q) = sum (distance (x, y + r, q));
    const Expr patch = sum (vertical (x + r, y, q));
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
        accum.update ().reorder (x, y, p).vectorize (
            x, lanes, TailStrategy::GuardWithIf);
        distance.compute_at (accum, p).vectorize (x, lanes,
                                                  TailStrategy::GuardWithIf);
        vertical.vectorize (x, lanes, TailStrategy::GuardWithIf);
        weight.vectorize (x, lanes, TailStrategy::GuardWithIf);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (Nlmeans, dt_nlmeans)
