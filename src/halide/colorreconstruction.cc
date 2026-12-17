/*
    This file is part of darktable,
    Copyright (C) 2015-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bilateral.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using Coordinate = dt::Bilateral::Coordinate;

class ColorReconstruction : public Generator<ColorReconstruction>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> width{ "grid_width" }, height{ "grid_height" }, depth{ "grid_depth" };
  Input<float> spatial{ "spatial" }, range{ "range" }, threshold{ "threshold" };
  Input<int> precedence{ "precedence" };
  Input<float> hue{ "hue" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, i, j, k, c, xi, yi, zi;
    const Target device_target = get_target();
    const Expr x0 = input.dim(0).min(), y0 = input.dim(1).min();
    const Expr w = input.dim(0).extent(), h = input.dim(1).extent();

    // each spatial column gathers the pixels nearest to it, so its lightness
    // bins need no atomic updates
    const Expr radius = cast<int>(ceil(.5f * spatial));
    RDom r(-radius, 2 * radius + 1, -radius, 2 * radius + 1);
    const Expr px = cast<int>(i * spatial) + r.x, py = cast<int>(j * spatial) + r.y;
    const Expr sx = x0 + clamp(px, 0, w - 1), sy = y0 + clamp(py, 0, h - 1);
    const Expr L = input(sx, sy, 0), a = input(sx, sy, 1), b = input(sx, sy, 2);
    const Expr inside = px >= 0 && px < w && py >= 0 && py < h;
    const Expr contribute = inside && L <= threshold
                            && Coordinate(px / spatial, width).nearest() == i
                            && Coordinate(py / spatial, height).nearest() == j;

    constexpr float pi = 3.141592653589793f;
    const Expr source_hue = select(a == 0.f && b == 0.f, 0.f, atan2(b, a));
    const Expr distance = abs(source_hue - hue);
    const Expr angle = min(distance, 2.f * pi - distance);
    const Expr weight = select(precedence == 1, sqrt(a * a + b * b),
                               precedence == 2, exp(-angle * angle / (pi * pi / 8.f)), 1.f);
    Func grid;
    grid(i, j, k, c) = 0.f;
    grid(i, j, Coordinate(L / range, depth).nearest(), c)
      += select(contribute, weight * select(c == 3, 1.f, input(sx, sy, c)), 0.f);

    const Region bounds = { { 0, width }, { 0, height }, { 0, depth }, { 0, 4 } };
    const auto schedule_grid = [&](Func f) {
      f.compute_root().bound(i, 0, width).bound(j, 0, height).bound(k, 0, depth)
       .bound(c, 0, 4).reorder(c, i, j, k).unroll(c);
      if(device_target.has_gpu_feature())
        f.gpu_tile(i, j, k, xi, yi, zi, 16, 16, 1, TailStrategy::GuardWithIf);
      else
        f.vectorize(i, device_target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(j);
    };
    schedule_grid(grid);
    Func filtered = grid;
    for(int axis = 0; axis < 3; axis++)
    {
      const Func source = BoundaryConditions::constant_exterior(filtered, 0.f, bounds);
      const auto at = [&](int d) {
        return source(i + (axis == 0 ? d : 0), j + (axis == 1 ? d : 0), k + (axis == 2 ? d : 0), c);
      };
      Func blur;
      blur(i, j, k, c) = (at(-2) + at(2) + 4.f * (at(-1) + at(1)) + 6.f * at(0)) / 16.f;
      schedule_grid(blur);
      filtered = blur;
    }

    const Expr lightness = input(x, y, 0);
    const Coordinate u((x - x0) / spatial, width), v((y - y0) / spatial, height);
    const Coordinate t(lightness / range, depth);
    const auto slice = [&](int channel) {
      return dt::Bilateral::slice(u, v, t, [&](Expr col, Expr row, Expr bin) {
        return filtered(col, row, bin, channel);
      });
    };
    const Expr amount = clamp(20.f / threshold * lightness - 19.f, 0.f, 1.f);
    const Expr correct = amount > 0.f && slice(3) > 0.f;
    const Expr scale = lightness / max(slice(0), .01f);
    const auto reconstruct = [&](int channel) {
      const Expr original = input(x, y, channel);
      return select(correct, lerp(original, slice(channel) * scale, amount), original);
    };
    output(x, y, c) = mux(c, { lightness, reconstruct(1), reconstruct(2), input(x, y, 3) });

    grid.update().reorder(c, r.x, r.y, i, j).unroll(c);
    if(device_target.has_gpu_feature())
      grid.update().gpu_tile(i, j, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    else
      grid.update().parallel(j);
    dt::schedule_rgba(device_target, input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorReconstruction, dt_colorreconstruct)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
