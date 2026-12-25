/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gain_map.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class DngGainMap : public Generator<DngGainMap>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, map{ "map" };
  Input<float> x0{ "x0" }, y0{ "y0" }, step{ "step" };
  Input<float> width{ "width" }, height{ "height" };
  Input<float> origin_x{ "origin_x" }, origin_y{ "origin_y" };
  Input<float> scale_x{ "scale_x" }, scale_y{ "scale_y" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // OpcodeList3 specifies map coordinates relative to raw pixel centers
    const Expr u = (x0 + (x - input.dim (0).min () + .5f) * step) / width;
    const Expr v = (y0 + (y - input.dim (1).min () + .5f) * step) / height;
    const Expr plane = min (c, map.dim (2).extent () - 1);
    const Expr gain = dt::sample_gain_map (map, (u - origin_x) * scale_x,
                                           (v - origin_y) * scale_y, plane);
    output (x, y, c) = input (x, y, c) * select (c == 3, 1.f, gain);

    map.dim (0).set_min (0).set_stride (map.dim (2).extent ());
    map.dim (1).set_min (0);
    map.dim (2).set_min (0).set_stride (1);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (DngGainMap, dt_dng_gain_map)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
