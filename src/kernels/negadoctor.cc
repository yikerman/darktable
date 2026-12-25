/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include <cfloat>
#include <cmath>

namespace
{
using namespace Halide;

class Negadoctor : public Generator<Negadoctor>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[4]> dmin{ "dmin" }, wb_high{ "wb_high" }, offset{ "offset" };
  Input<float> threshold{ "threshold" }, exposure{ "exposure" },
      black{ "black" };
  Input<float> grade{ "grade" }, soft_clip{ "soft_clip" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr base = mux (c, { dmin[0], dmin[1], dmin[2], dmin[3] });
    const Expr gain
        = mux (c, { wb_high[0], wb_high[1], wb_high[2], wb_high[3] });
    const Expr bias = mux (c, { offset[0], offset[1], offset[2], offset[3] });

    // film presets can have zero base and gain in the fourth channel
    const Expr density
        = max (base / max (input (x, y, c), threshold), FLT_MIN);
    const Expr transmission
        = exp (bias * std::log (10.f) - gain * log (density));
    const Expr paper
        = pow (max (-(exposure * transmission + black), 0.f), grade);
    const Expr span = 1.f - soft_clip;
    const Expr rolloff
        = 1.f - span * exp ((soft_clip - paper) / max (span, FLT_MIN));
    output (x, y, c) = select (paper > soft_clip, rolloff, paper);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Negadoctor, dt_negadoctor)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
