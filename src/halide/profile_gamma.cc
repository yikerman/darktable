/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "pointwise.h"

#include <cmath>

namespace
{
using namespace Halide;

class ProfileGamma : public Generator<ProfileGamma>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> lut{ "lut" };
  Input<float[3]> coeff{ "coeff" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    lut.dim(0).set_bounds(0, 65536);
    const Expr value = input(x, y, c);
    output(x, y, c) = select(c == 3, value, dt::curve(lut, coeff, value));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

class ProfileLog : public Generator<ProfileLog>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> grey{ "grey" }, shadows{ "shadows" }, range{ "range" };
  Input<int> mask_display{ "mask_display" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    // floor the signal before taking the logarithm to suppress pepper noise
    constexpr float noise = 0x1p-16f;
    const Expr value = input(x, y, c);
    const Expr signal = max(value / grey, noise);
    const Expr stops = log(signal) / std::log(2.f);
    const Expr adjusted = max((stops - shadows) / range, noise);
    output(x, y, c) = select(c == 3 && mask_display != 0, value, adjusted);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ProfileGamma, dt_profile_gamma)
HALIDE_REGISTER_GENERATOR(ProfileLog, dt_profile_log)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
