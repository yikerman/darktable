/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

class RGBLevels : public Generator<RGBLevels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[3]> black{ "black" }, range{ "range" }, gamma{ "gamma" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    dt::RGB result;
    for(int i = 0; i < 3; i++)
      result[i] = dt::levels(input(x, y, i), black[i], range[i], gamma[i]);
    output(x, y, c) = mux(c, { result[0], result[1], result[2], input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

template<typename Norm>
class RGBLevelsRatio : public Generator<RGBLevelsRatio<Norm>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float> black{ "black" }, range{ "range" }, gamma{ "gamma" };
  Norm norm;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr value = norm({ input(x, y, 0), input(x, y, 1), input(x, y, 2) });
    const Expr mapped = dt::levels(value, black, range, gamma);
    const Expr ratio = select(value > black, mapped / value, 0.f);
    output(x, y, c) = input(x, y, c) * ratio;
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(RGBLevels, dt_rgblevels)
HALIDE_REGISTER_GENERATOR(RGBLevelsRatio<dt::RGBNorm>, dt_rgblevels_norm)
HALIDE_REGISTER_GENERATOR(RGBLevelsRatio<dt::TRCLuminance>, dt_rgblevels_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
