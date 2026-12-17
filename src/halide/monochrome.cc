/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bilateral.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Monochrome : public Generator<Monochrome>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> a{ "a" }, b{ "b" }, variance{ "variance" }, highlights{ "highlights" };
  dt::Bilateral bilateral;
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Func filter;
    const Expr da = input(x, y, 1) - a, db = input(x, y, 2) - b;
    const Expr distance = clamp((da * da + db * db) / variance, 0.f, 1.f);
    // dt_fast_expf in common/math.h defines the color filter's response
    constexpr int one = 0x3f800000, e = 0x402df854;
    const Expr bits = cast<int>(one - distance * (e - one));
    filter(x, y) = 100.f * reinterpret<float>(bits);

    const Expr delta = bilateral.detail(get_target(), input, filter, x, y);
    const Expr response = max(filter(x, y) + delta, 0.f);
    const Expr L = input(x, y, 0);
    const Expr u = clamp(L * .01f, 0.f, 1.f);
    const Expr low = u / .6f - 1.f, high = (1.f - u) / .4f;
    const Expr envelope = select(u < .6f, 1.f - low * low, high * high * (3.f - 2.f * high));
    const Expr amount = envelope + (1.f - envelope) * (1.f - highlights);
    const Expr mapped = lerp(L, L * response * .01f, amount);
    output(x, y, c) = mux(c, { mapped, 0.f, 0.f, input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Monochrome, dt_monochrome)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
