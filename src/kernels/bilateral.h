/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
struct Bilateral
{
  Halide::GeneratorInput<int> width{ "grid_width" }, height{ "grid_height" },
      depth{ "grid_depth" };
  Halide::GeneratorInput<float> sigma{ "sigma" }, spatial{ "spatial" },
      range{ "range" }, gain{ "gain" };
  Halide::GeneratorInput<int> dx{ "grid_dx" }, dy{ "grid_dy" };

  struct Coordinate
  {
    Halide::Expr cell, fraction;

    Coordinate (Halide::Expr position, Halide::Expr size)
    {
      using namespace Halide;
      const Expr value = clamp (position, 0.f, cast<float> (size - 1));
      cell = min (cast<int> (value), size - 2);
      fraction = value - cell;
    }

    Halide::Expr
    nearest () const
    {
      return cell + Halide::select (fraction >= .5f, 1, 0);
    }
  };

  template <typename Sample>
  static Halide::Expr
  slice (const Coordinate &u, const Coordinate &v, const Coordinate &t,
         Sample sample)
  {
    using namespace Halide;
    const auto plane = [&] (Expr bin)
      {
        const Expr a = lerp (sample (u.cell, v.cell, bin),
                             sample (u.cell + 1, v.cell, bin), u.fraction);
        const Expr b = lerp (sample (u.cell, v.cell + 1, bin),
                             sample (u.cell + 1, v.cell + 1, bin), u.fraction);
        return lerp (a, b, v.fraction);
      };
    return lerp (plane (t.cell), plane (t.cell + 1), t.fraction);
  }

  template <typename Image>
  Halide::Expr
  detail (const Halide::Target &target, const Image &image, Halide::Func guide,
          Halide::Expr x, Halide::Expr y)
  {
    using namespace Halide;
    Var i, j, k;
    const Expr x0 = image.dim (0).min (), y0 = image.dim (1).min ();
    const Expr w = image.dim (0).extent (), h = image.dim (1).extent ();
    // evaluate tent weights on the full image's lattice for every tile
    const Expr first_x = cast<int> (dx * spatial),
               first_y = cast<int> (dy * spatial);

    // each spatial column owns its range bins. Gather the support of its
    // two tent weights so no two threads add to the same bin
    Func grid;
    grid (i, j, k) = 0.f;
    const Expr radius = cast<int> (ceil (sigma));
    RDom r (-radius, 2 * radius + 1, -radius, 2 * radius + 1, 0, 2);
    const Expr gx = first_x + i, gy = first_y + j;
    const Expr px = cast<int> (gx * sigma) + r.x;
    const Expr py = cast<int> (gy * sigma) + r.y;
    const Expr inside = px >= dx && px < dx + w && py >= dy && py < dy + h;
    const Expr value = guide (x0 + clamp (px - dx, 0, w - 1),
                              y0 + clamp (py - dy, 0, h - 1));
    const Coordinate z (value * range, depth);
    const auto position = [&] (Expr p, Expr origin)
      { return strict_float (p * spatial) - origin; };
    const Expr wx = max (1.f - abs (position (px, gx)), 0.f);
    const Expr wy = max (1.f - abs (position (py, gy)), 0.f);
    const Expr wz = select (r.z == 0, 1.f - z.fraction, z.fraction);
    const Expr weight = strict_float (wx * wy * 100.f / (sigma * sigma) * wz);
    grid (i, j, z.cell + r.z) += select (inside, weight, 0.f);

    const Region bounds = { { 0, width }, { 0, height }, { 0, depth } };
    Func horizontal, vertical, derivative;
    const Func source
        = BoundaryConditions::constant_exterior (grid, 0.f, bounds);
    horizontal (i, j, k)
        = (source (i - 2, j, k) + source (i + 2, j, k)
           + 4.f * (source (i - 1, j, k) + source (i + 1, j, k))
           + 6.f * source (i, j, k))
          / 16.f;
    const Func rows
        = BoundaryConditions::constant_exterior (horizontal, 0.f, bounds);
    vertical (i, j, k) = (rows (i, j - 2, k) + rows (i, j + 2, k)
                          + 4.f * (rows (i, j - 1, k) + rows (i, j + 1, k))
                          + 6.f * rows (i, j, k))
                         / 16.f;
    const Func planes
        = BoundaryConditions::constant_exterior (vertical, 0.f, bounds);
    derivative (i, j, k)
        = (4.f * (planes (i, j, k + 1) - planes (i, j, k - 1))
           + 2.f * (planes (i, j, k + 2) - planes (i, j, k - 2)))
          / 16.f;

    Var xi, yi, zi;
    for (Func f : { grid, horizontal, vertical, derivative })
      {
        f.compute_root ()
            .bound (i, 0, width)
            .bound (j, 0, height)
            .bound (k, 0, depth);
        if (target.has_gpu_feature ())
          f.gpu_tile (i, j, k, xi, yi, zi, 16, 16, 1,
                      TailStrategy::GuardWithIf);
        else
          f.vectorize (i, target.natural_vector_size<float> (),
                       TailStrategy::GuardWithIf)
              .parallel (j);
      }
    grid.update ().reorder (r.z, r.x, r.y, i, j).unroll (r.z);
    if (target.has_gpu_feature ())
      grid.update ().gpu_tile (i, j, xi, yi, 16, 16,
                               TailStrategy::GuardWithIf);
    else
      grid.update ().parallel (j);

    const Coordinate u (position (x - x0 + dx, first_x), width);
    const Coordinate v (position (y - y0 + dy, first_y), height);
    const Coordinate t (guide (x, y) * range, depth);
    return gain * slice (u, v, t, derivative);
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
