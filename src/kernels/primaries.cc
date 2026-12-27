/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Primaries : public Generator<Primaries>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const dt::RGB rgb = dt::transform (
        matrix, { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    // extreme primary rotations amplify cancellation at scalar tile tails
    output (x, y, c) = mux (c, { strict_float (rgb[0]), strict_float (rgb[1]),
                                 strict_float (rgb[2]), input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

// moves colors outside of a gamut to its edge
class ClipGamut : public Generator<ClipGamut>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> to{ "to" }, from{ "from" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const dt::RGB rgb{ input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    dt::RGB inside = dt::transform (to, rgb);
    const Expr outside = min (inside[0], inside[1], inside[2]) < 0.f;
    for (auto &channel : inside)
      channel = max (channel, 0.f);
    const dt::RGB back = dt::transform (from, inside);
    output (x, y, c)
        = mux (c, { select (outside, back[0], rgb[0]),
                    select (outside, back[1], rgb[1]),
                    select (outside, back[2], rgb[2]), input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Primaries, dt_primaries)
HALIDE_REGISTER_GENERATOR (ClipGamut, dt_clip_gamut)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
