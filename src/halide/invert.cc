/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "geometry.h"

namespace
{
using namespace Halide;

class Invert : public Generator<Invert>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[4]> film{ "film" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr raw = sensor.filters != 0;
    const Expr channel = select(raw, sensor.color(x, y), c);
    const Expr negative = mux(channel, { film[0], film[1], film[2], film[3] }) - input(x, y, c);
    output(x, y, c) = select(raw, clamp(negative, 0.f, 1.f), negative);
    dt::schedule_geometry(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Invert, dt_invert)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
