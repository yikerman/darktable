/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

template<typename Input, typename Output>
static void _schedule(const Target &target, Input &input, Output &output, Func total, Var x, Var y, Var c)
{
  input.dim(0).set_min(0);
  input.dim(1).set_min(0);
  input.dim(2).set_bounds(0, 1).set_stride(1);
  dt::interleaved_rgba(output);
  output.bound(c, 0, 4).reorder(c, x, y).unroll(c);
  if(target.has_gpu_feature())
  {
    Var xi, yi;
    output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    total.compute_at(output, xi);
  }
  else
  {
    output.parallel(y);
    total.compute_at(output, x);
  }
}

struct Axis
{
  Expr position, weight, norm;

  Axis(Expr coordinate, Expr extent, Expr i, Expr samples, int cell)
  {
    const Expr left = cast<int>(coordinate);
    const Expr fraction = coordinate - left;
    const Expr start = min(left, (extent - 3 * cell) / cell);
    const Expr count = min(samples, (extent - 3 * cell + 1) / cell - start);
    const Expr full = count == samples;
    position = (start + i) * cell;
    weight = select(i == 0, 1.f - fraction, i <= count, 1.f, full, fraction, 0.f);
    // even monochrome counts pixel pairs when a footprint is clipped
    norm = select(full, samples + 1.f, (count * cell) / 2 + 1.f - fraction);
  }
};

template<int cell>
class Thumbnail : public Generator<Thumbnail<cell>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float> step{ "step" };
  GeneratorInput<uint32_t> filters{ "filters" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr stride = step / cell;
    const Expr samples = cast<int>(stride + .5f);
    RDom r(0, samples + 2, 0, samples + 2);
    const Axis u(x * stride, input.dim(0).extent(), r.x, samples, cell);
    const Axis v(y * stride, input.dim(1).extent(), r.y, samples, cell);
    const Expr weight = u.weight * v.weight, norm = u.norm * v.norm;
    const Func raw = BoundaryConditions::repeat_edge(input);
    Func total;
    if constexpr(cell == 1)
    {
      total(x, y) += weight * raw(u.position, v.position, 0);
      output(x, y, c) = select(c == 3, 0.f, max(0.f, total(x, y)) / norm);
    }
    else
    {
      // align every cell to the red site of an RGGB block
      const Expr first = select(dt::bayer_color(1, 0, filters) == 1, 0, 1);
      const Expr top = select(dt::bayer_color(first, 0, filters) == 0, 0, 1);
      const Expr i = u.position + (first ^ top), j = v.position + top;
      total(x, y) += Tuple(weight * raw(i, j, 0),
                           weight * (raw(i+1, j, 0) + raw(i, j+1, 0)),
                           weight * raw(i+1, j+1, 0));
      const Expr value = mux(c, { total(x, y)[0], .5f * total(x, y)[1], total(x, y)[2], 0.f });
      output(x, y, c) = max(0.f, value) / norm;
    }
    _schedule(this->get_target(), input, output, total, x, y, c);
  }
};

class XTrans : public Generator<XTrans>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> step{ "step" };
  dt::Sensor sensor;
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr cells = max(1, cast<int>(step / 3.f)) + 1;
    const auto start = [&](Expr p, Expr extent) {
      return clamp(cast<int>((p - .5f) * step + .5f), 0, extent - 3);
    };
    const Expr width = max(3, input.dim(0).extent()), height = max(3, input.dim(1).extent());
    const Expr left = start(x, width), top = start(y, height);
    const Expr cols = min(cells, (width - left) / 3), rows = min(cells, (height - top) / 3);
    RDom r(0, 3 * cells, 0, 3 * cells);
    r.where(r.x < 3 * cols && r.y < 3 * rows);
    const Expr u = left + r.x, v = top + r.y;
    const Expr color = sensor.color(u, v);
    const Func raw = BoundaryConditions::repeat_edge(input);
    const Expr sample = raw(u, v, 0);
    Func total;
    total(x, y) += Tuple(select(color == 0, sample, 0.f), select(color == 1, sample, 0.f),
                         select(color == 2, sample, 0.f));
    // use the average 2:5:2 ratio across the 3x3 cell phases
    const Expr value = mux(c, { total(x, y)[0], total(x, y)[1], total(x, y)[2], 0.f });
    output(x, y, c) = max(0.f, value) / (cols * rows * select(c == 1, 5, 2));

    _schedule(get_target(), input, output, total, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Thumbnail<1>, dt_thumbnail_mono)
HALIDE_REGISTER_GENERATOR(Thumbnail<2>, dt_thumbnail_bayer)
HALIDE_REGISTER_GENERATOR(XTrans, dt_thumbnail_xtrans)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
