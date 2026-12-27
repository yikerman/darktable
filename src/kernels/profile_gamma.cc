/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "pointwise.h"

#include <numbers>

namespace
{
using namespace Halide;

class ProfileGamma : public Generator<ProfileGamma>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> linear{ "linear" }, gamma{ "gamma" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // the power base at the join simplifies to gamma * linear. expanding
    // the affine term there avoids cancellation for very small gamma
    const Expr join = gamma * linear;
    const Expr g = gamma * (1.f - linear) / (1.f - join);
    const auto sample = [&] (Expr index)
      {
        const Expr u = cast<float> (index) / 65536.f;
        const Expr base = join + (u - linear) * (1.f - join) / (1.f - linear);
        const Expr slope = select (gamma == 0.f, 1.f, pow (join, g));
        return select (linear == 1.f || gamma == 1.f, u, u < linear,
                       slope * (u / linear), gamma == 0.f, 1.f,
                       pow (max (base, 0.f), g));
      };
    const Expr value = input (x, y, c);
    output (x, y, c)
        = select (c == 3, value, dt::fitted_curve (value, sample));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class ProfileLog : public Generator<ProfileLog>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> grey{ "grey" }, shadows{ "shadows" }, range{ "range" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    constexpr float noise = 0x1p-16f;
    const Expr value = input (x, y, c);
    const Expr signal = max (value / grey, noise);
    const Expr stops = log (signal) / std::numbers::ln2_v<float>;
    const Expr adjusted = max ((stops - shadows) / range, noise);
    output (x, y, c) = select (c == 3, value, adjusted);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (ProfileGamma, dt_profile_gamma)
HALIDE_REGISTER_GENERATOR (ProfileLog, dt_profile_log)
