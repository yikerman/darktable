/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class ZoneSystem : public Generator<ZoneSystem>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> map{ "map" };
  Input<int> mask{ "mask" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    map.dim(0).set_min(0);
    const Expr zones = map.dim(0).extent() / 2;
    const Expr lightness = input(x, y, 0);
    const Expr zone = clamp(cast<int>(lightness * (zones / 100.f)), 0, zones - 1);
    const Expr scale = map(2 * zone) + select(zone > 0, map(2 * zone + 1) / lightness, 0.f);
    const Expr value = input(x, y, c);
    output(x, y, c) = select(c == 3 && mask != 0, value, value * scale);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

class ZoneReadout : public Generator<ZoneReadout>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, processed{ "processed" };
  Input<int> zones{ "zones" };
  dt::Gaussian gaussian;
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Func pair;
    pair(x, y, c) = select(c == 0, input(x, y, 0), processed(x, y, 0));
    const auto lightness = [](Expr v, Expr) { return clamp(v, 0.f, 100.f); };
    const Func blurred = gaussian.blur(get_target(), input, pair, 2, lightness);
    output(x, y, c) = floor(clamp(blurred(x, y, c) * (zones - 1) / 100.f, 0.f, cast<float>(zones - 2)));

    dt::interleaved_rgba(input);
    dt::interleaved_rgba(processed);
    output.dim(0).set_stride(2);
    output.dim(2).set_bounds(0, 2).set_stride(1);
    output.bound(c, 0, 2).reorder(c, x, y).unroll(c);
    if(get_target().has_gpu_feature())
    {
      Var xi, yi;
      output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
    else
      output.vectorize(x, get_target().natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
  }
};
}

HALIDE_REGISTER_GENERATOR(ZoneSystem, dt_zonesystem)
HALIDE_REGISTER_GENERATOR(ZoneReadout, dt_zone_readout)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
