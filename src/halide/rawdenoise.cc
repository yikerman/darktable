/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "wavelet.h"

namespace
{
using namespace Halide;

template<typename Output>
void _schedule(const Target &target, Output &output, Var x, Var y, Var c, int channels)
{
  output.dim(0).set_stride(channels);
  output.dim(2).set_bounds(0, channels).set_stride(1);
  output.bound(c, 0, channels).reorder(c, x, y).unroll(c);
  if(target.has_gpu_feature())
  {
    Var xi, yi;
    output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
  }
  else
    output.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
}

class Bayer : public Generator<Bayer>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> plane{ "plane" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr sx = 2*x - input.dim(0).min() + (plane >> 1);
    const Expr sy = 2*y - input.dim(1).min() + (plane & 1);
    output(x, y, c) = select(c == 0, sqrt(max(0.f, input(sx, sy, 0))), 0.f);
    input.dim(2).set_bounds(0, 1).set_stride(1);
    _schedule(get_target(), output, x, y, c, 2);
  }
};

class XTrans : public Generator<XTrans>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<int> plane{ "plane" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr left = input.dim(0).min(), right = input.dim(0).max();
    const Expr top = input.dim(1).min(), bottom = input.dim(1).max();
    const Func src = BoundaryConditions::repeat_edge(input);
    Func match, filled;
    match(x, y) = sensor.color(x, y) == plane;
    const auto value = [&](Expr u, Expr v) { return max(0.f, src(u, v, 0)); };

    // gather the last writer in the original top-to-bottom, left-to-right pass.
    // red and blue spread to eight neighbors, green only to the right and below
    const Expr center = value(x, y);
    const Expr side = select(y == top || y == bottom, -1.f, center);
    const Expr first = select(match(x, y), center,
                              y > top && match(x, y-1), value(x, y-1),
                              match(x+1, y), value(x+1, y),
                              y > top && match(x+1, y-1), value(x+1, y-1), side);
    const Expr last = select(match(x, y), center,
                             match(x-1, y), value(x-1, y),
                             y > top && match(x, y-1), value(x, y-1),
                             y > top && match(x-1, y-1), value(x-1, y-1), side);
    const Expr green = select(match(x, y), center,
                              match(x-1, y), value(x-1, y),
                              y > top && match(x, y-1), value(x, y-1), -1.f);
    // the two side columns have asymmetric footprints
    const Expr above = select(x+1 < right && match(x+1, y-1), value(x+1, y-1),
                              match(x, y-1), value(x, y-1),
                              x-1 > left && match(x-1, y-1), value(x-1, y-1), -1.f);
    const Expr rb = select(match(x+1, y), value(x+1, y),
                           match(x, y), center,
                           x-1 > left && match(x-1, y), value(x-1, y),
                           y > top, above, -1.f);
    const Expr row = select(x == left, first, x == right, last, plane == 1, green, rb);
    const Expr below = select(x+1 < right && match(x+1, y+1), value(x+1, y+1),
                              match(x, y+1), value(x, y+1),
                              x > left && match(x-1, y+1), value(x-1, y+1), row);
    filled(x, y) = select(plane != 1 && y < bottom, below, row);

    // missing donors at the top or bottom use the completed adjacent row
    const Expr sample = select(filled(x, y) < 0.f, filled(x, select(y == top, top+1, bottom-1)), filled(x, y));
    output(x, y, c) = select(c == 0, sqrt(sample), 0.f);
    input.dim(2).set_bounds(0, 1).set_stride(1);
    _schedule(get_target(), output, x, y, c, 2);
  }
};

class Wavelet : public Generator<Wavelet>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> step{ "step" };
  Input<float> threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Func blur = dt::wavelet_low(input, step);
    const Expr low = blur(x, y, 0);
    const Expr diff = input(x, y, 0) - low;
    const Expr detail = max(diff - threshold, 0.f) + min(diff + threshold, 0.f);
    output(x, y, c) = select(c == 0, low, input(x, y, 1) + detail);
    input.dim(0).set_stride(2);
    input.dim(2).set_bounds(0, 2).set_stride(1);
    _schedule(get_target(), output, x, y, c, 2);
  }
};

class Scatter : public Generator<Scatter>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<int> plane{ "plane" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr left = input.dim(0).min(), top = input.dim(1).min();
    const Expr xtrans = sensor.filters == 9;
    const Expr bayer_plane = 2 * ((x - left) & 1) + ((y - top) & 1);
    const Expr sx = min(input.dim(0).max(), select(xtrans, x, left + (x - left) / 2));
    const Expr sy = min(input.dim(1).max(), select(xtrans, y, top + (y - top) / 2));
    const Expr value = input(sx, sy, 0) + input(sx, sy, 1);
    // the planes partition the output. Leave the other planes' stores intact
    const Expr write = select(xtrans, sensor.color(x, y), bayer_plane) == plane;
    output(x, y, c) = select(write, value * value, undef<float>());
    input.dim(0).set_stride(2);
    input.dim(2).set_bounds(0, 2).set_stride(1);
    _schedule(get_target(), output, x, y, c, 1);
  }
};
}

HALIDE_REGISTER_GENERATOR(Bayer, dt_rawdenoise_bayer)
HALIDE_REGISTER_GENERATOR(XTrans, dt_rawdenoise_xtrans)
HALIDE_REGISTER_GENERATOR(Wavelet, dt_rawdenoise_wavelet)
HALIDE_REGISTER_GENERATOR(Scatter, dt_rawdenoise_scatter)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
