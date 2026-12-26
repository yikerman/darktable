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

class Colorize : public Generator<Colorize>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> hue{ "hue" }, saturation{ "saturation" },
      lightness{ "lightness" };
  Input<float> source_mix{ "source_mix" };
  Input<float[9]> to_xyz{ "to_xyz" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const auto rgb = dt::hsl_to_rgb (hue, saturation, lightness);
    const auto tint = dt::xyz_to_lab (dt::transform (to_xyz, rgb));
    const Expr mixed = tint[0] + source_mix * (input (x, y, 0) - 50.f);
    output (x, y, c) = mux (c, { mixed, tint[1], tint[2], input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class PickTint : public Generator<PickTint>
{
public:
  Input<float[3]> rgb{ "rgb" };
  Input<int> srgb{ "srgb" };
  Output<Buffer<float, 1>> tint{ "tint" };

  void
  generate ()
  {
    Var c;
    dt::RGB color;
    for (int i = 0; i < 3; ++i)
      color[i] = select (srgb != 0, dt::encode_srgb (rgb[i]),
                         clamp (rgb[i], 0.f, 1.f));
    const auto hsl = dt::rgb_to_hsl (color);
    tint (c) = select (c == 0, hsl[0], clamp (hsl[1], 0.f, 1.f));
    tint.dim (0).set_bounds (0, 2);
  }
};
}

HALIDE_REGISTER_GENERATOR (Colorize, dt_colorize)
HALIDE_REGISTER_GENERATOR (PickTint, dt_colorize_pick)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
