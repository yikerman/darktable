/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class ColorChecker : public Generator<ColorChecker>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> table{ "table" };
  Input<int> patches{ "patches" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr width = patches + 4;
    table.dim(0).set_bounds(0, 3 * (patches + width));
    const Expr lab[] = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };

    RDom p(0, patches);
    Expr r2 = 0.f;
    for(int k = 0; k < 3; k++)
    {
      const Expr d = lab[k] - table(3 * p + k);
      r2 += d * d;
    }
    const Expr phi = r2 * log(max(r2, 1e-8f));
    const Expr start = 3 * patches + min(c, 2) * width;
    const Expr base = start + patches;
    Func value;
    value(x, y, c) = table(base) + table(base + 1) * lab[0] + table(base + 2) * lab[1]
                   + table(base + 3) * lab[2];
    value(x, y, c) += table(start + p) * phi;
    output(x, y, c) = select(c == 3, 0.f, value(x, y, c));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorChecker, dt_colorchecker)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
