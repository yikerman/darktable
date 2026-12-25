/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "gaussian.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Lowpass : public Generator<Lowpass>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, base{ "base" };
  Input<float> contrast{ "contrast" }, brightness{ "brightness" };
  Input<float> saturation{ "saturation" };
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr lightness
        = dt::adjust_lightness (base (x, y, 0), contrast, brightness, 5.f);
    const dt::LabClamp limit{ unbound };
    output (x, y, c)
        = mux (c, { lightness, limit (base (x, y, 1) * saturation, 1),
                    limit (base (x, y, 2) * saturation, 2), input (x, y, 3) });
    dt::interleaved_rgba (base);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Lowpass, dt_lowpass)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
