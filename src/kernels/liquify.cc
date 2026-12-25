/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "warp.h"

namespace
{
using namespace Halide;

class LiquifyMap : public Generator<LiquifyMap>
{
public:
  Input<Buffer<float, 1>> stamps{ "stamps" };
  Input<Buffer<int32_t, 1>> tiles{ "tiles" };
  Input<int> side{ "side" }, oversample{ "oversample" };
  Output<Buffer<float, 3>> map{ "map" };

  void
  generate ()
  {
    Var x, y, c;
    stamps.dim (0).set_min (0);
    tiles.dim (0).set_min (0);
    map.dim (0).set_stride (2);
    map.dim (2).set_bounds (0, 2).set_stride (1);

    // each tile lists its stamps in path order
    const Expr nx = (map.dim (0).extent () + side - 1) / side;
    const Expr tile = (x - map.dim (0).min ()) / side
                      + nx * ((y - map.dim (1).min ()) / side);
    RDom i (0, tiles.dim (0).extent ());
    i.where (i >= tiles (tile) && i < tiles (tile + 1));
    const Expr offset = clamp (tiles (i), 0, stamps.dim (0).max () - 6);
    const Expr dx = x - stamps (offset), dy = y - stamps (offset + 1);
    const Expr distance
        = cast<int> (sqrt (dx * dx + dy * dy) * oversample + .5f);
    const Expr last = cast<int> (stamps (offset + 5));
    const Expr weight = stamps (
        clamp (offset + 6 + min (distance, last), 0, stamps.dim (0).max ()));
    const Expr radial = stamps (offset + 4);
    Func delta;
    delta (x, y) = Tuple (0.f, 0.f);
    delta (x, y) = Tuple (
        delta (x, y)[0] + weight * (stamps (offset + 2) + radial * dx),
        delta (x, y)[1] + weight * (stamps (offset + 3) + radial * dy));
    map (x, y, c) = select (c == 0, delta (x, y)[0], delta (x, y)[1]);

    map.bound (c, 0, 2).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        map.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        delta.compute_at (map, xi);
      }
    else
      {
        map.parallel (y);
        delta.compute_at (map, x);
      }
  }
};

class Liquify : public Generator<Liquify>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, map{ "map" };
  Input<int> width{ "width" }, lanczos{ "lanczos" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    map.dim (0).set_stride (2);
    map.dim (2).set_bounds (0, 2).set_stride (1);
    const Func source = BoundaryConditions::constant_exterior (input, 0.f);
    output (x, y, c) = source (x, y, c);

    // leave unwarped samples untouched even for filters with negative lobes
    RDom p (map.dim (0).min (), map.dim (0).extent (), map.dim (1).min (),
            map.dim (1).extent ());
    const Expr dx = map (p.x, p.y, 0), dy = map (p.x, p.y, 1);
    const Expr value
        = dt::warp (input, p.x + dx, p.y + dy, c, width, lanczos != 0);
    // a data-dependent RDom predicate can read the map before the GPU tile
    // bounds check
    output (p.x, p.y, c) = select (
        dx == 0.f && dy == 0.f, source (p.x, p.y, c),
        input.dim (2).extent () == 1, clamp (value, 0.f, 1.f), value);

    dt::schedule_geometry (get_target (), input, output, x, y, c);
    Stage patch = output.update ().reorder (c, p.x, p.y);
    if (get_target ().has_gpu_feature ())
      {
        RVar xi, yi;
        patch.gpu_tile (p.x, p.y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      patch.parallel (p.y);
    patch.specialize (width == 1);
    patch.specialize (width == 2 && lanczos == 0);
    patch.specialize (width == 2);
    patch.specialize (width == 3);
  }
};
}

HALIDE_REGISTER_GENERATOR (LiquifyMap, dt_liquify_map)
HALIDE_REGISTER_GENERATOR (Liquify, dt_liquify)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
