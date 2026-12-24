/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "geometry.h"

namespace
{
using namespace Halide;

struct Circle
{
  GeneratorInput<int> radius{ "radius" };

  Expr operator()(Expr x, Expr y) const
  {
    // the old separable filter starts with sample 1 on both axes
    const auto weight = [&](Expr i) {
      const Expr t = 1.f - abs(cast<float>(i + 1 - radius) / radius);
      return t * t * (3.f - 2.f * t);
    };
    return weight(x) * weight(y);
  }
};

struct Drawn
{
  GeneratorInput<Buffer<float, 3>> mask{ "mask" };
  GeneratorInput<float> scale{ "scale" }, opacity{ "opacity" };

  Expr operator()(Expr x, Expr y)
  {
    mask.dim(0).set_min(0);
    mask.dim(1).set_min(0);
    mask.dim(2).set_bounds(0, 1).set_stride(1);
    // reassociating the division can change which mask sample is selected
    return mask(cast<int>(strict_float(x / scale)), cast<int>(strict_float(y / scale)), 0) * opacity;
  }
};

template<typename Coverage>
class Spots : public Generator<Spots<Coverage>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> left{ "left" }, top{ "top" }, width{ "width" }, height{ "height" };
  GeneratorInput<int> dx{ "dx" }, dy{ "dy" }, x0{ "x0" }, y0{ "y0" };
  Coverage coverage;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    RDom r(left, width, top, height);
    const Expr f = coverage(r.x - x0, r.y - y0);
    // only the destination accumulates prior spots. Donors always read the original
    output(x, y, c) = undef<float>();
    output(r.x, r.y, c) = (1.f - f) * output(r.x, r.y, c) + f * input(r.x - dx, r.y - dy, c);

    const Target device_target = this->get_target();
    dt::schedule_geometry(device_target, input, output, x, y, c);
    output.update().reorder(c, r.x, r.y);
    if(device_target.has_gpu_feature())
    {
      RVar xi, yi;
      output.update().gpu_tile(r.x, r.y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
    else
      output.update().parallel(r.y);
  }
};
}

HALIDE_REGISTER_GENERATOR(Spots<Circle>, dt_spots_circle)
HALIDE_REGISTER_GENERATOR(Spots<Drawn>, dt_spots_drawn)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
