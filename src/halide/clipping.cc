/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "warp.h"

namespace
{
using namespace Halide;

class Clipping : public Generator<Clipping>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> inverse{ "inverse" };
  Input<float> cx{ "cx" }, cy{ "cy" }, kh{ "kh" }, kv{ "kv" };
  Input<float> dx{ "dx" }, dy{ "dy" };
  Input<int> width{ "width" }, lanczos{ "lanczos" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    // the legacy horizontal and vertical corrections are sequential
    const Expr u = x + cx;
    const Expr v = (y + cy) / (1.f + u * kh);
    const Expr w = u / (1.f + v * kv);
    const auto row = [&](int i) {
      return inverse[3*i] * w + inverse[3*i + 1] * v + inverse[3*i + 2];
    };
    const Expr sx = row(0) / row(2) + dx, sy = row(1) / row(2) + dy;
    const Expr value = dt::warp(input, sx, sy, c, width, lanczos != 0);
    output(x, y, c) = select(input.dim(2).extent() == 1, clamp(value, 0.f, 1.f), value);
    dt::schedule_warp(get_target(), input, output, x, y, c, width, lanczos != 0);
  }
};
}

HALIDE_REGISTER_GENERATOR(Clipping, dt_clipping)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
