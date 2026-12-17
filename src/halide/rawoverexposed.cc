/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class RawClipping : public Generator<RawClipping>
{
public:
  Input<Buffer<uint16_t, 3>> raw{ "raw" };
  Input<Buffer<float, 3>> coordinates{ "coordinates" };
  dt::Sensor sensor;
  Input<uint32_t> level{ "level" };
  Output<Buffer<uint16_t, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Func samples = BoundaryConditions::repeat_edge(raw);
    const Expr u = cast<int>(coordinates(x, y, 0)), v = cast<int>(coordinates(x, y, 1));
    const Expr inside = u >= 0 && v >= 0 && u < raw.dim(0).extent() && v < raw.dim(1).extent();
    const Expr clipped = inside && cast<uint32_t>(samples(u, v, 0)) >= level;
    output(x, y, c) = cast<uint16_t>(select(clipped, sensor.color(u, v) + 1, 0));

    raw.dim(0).set_min(0);
    raw.dim(1).set_min(0);
    raw.dim(2).set_bounds(0, 1).set_stride(1);
    coordinates.dim(0).set_stride(2);
    coordinates.dim(2).set_bounds(0, 2).set_stride(1);
    output.dim(2).set_bounds(0, 1).set_stride(1);
    output.bound(c, 0, 1).reorder(c, x, y).unroll(c);
    output.vectorize(x, get_target().natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
  }
};

class RawOverexposed : public Generator<RawOverexposed>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<uint16_t, 3>> mask{ "mask" };
  Input<float[12]> palette{ "palette" };
  Input<int> false_color{ "false_color" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr code = cast<int>(mask(x, y, 0));
    const Expr value = input(x, y, c);
    const auto color = [&](int k) {
      return mux(c, { palette[3*k], palette[3*k+1], palette[3*k+2], value });
    };
    const Expr mark = mux(code, { value, color(0), color(1), color(2), color(3) });
    output(x, y, c) = select(false_color != 0, select(code == c+1, 0.f, value), mark);
    mask.dim(2).set_bounds(0, 1).set_stride(1);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(RawClipping, dt_raw_clipping)
HALIDE_REGISTER_GENERATOR(RawOverexposed, dt_rawoverexposed)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
