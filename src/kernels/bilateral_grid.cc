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

class Bilateral : public Generator<Bilateral>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Bilateral grid;
  Input<int> clear_alpha{ "clear_alpha" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func guide;
    guide (x, y) = input (x, y, 0);
    const Expr detail = grid.detail (get_target (), input, guide, x, y);
    output (x, y, c)
        = select (c == 0, max (guide (x, y) + detail, 0.f),
                  c == 3 && clear_alpha != 0, 0.f, input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Bilateral, dt_bilateral_grid)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
