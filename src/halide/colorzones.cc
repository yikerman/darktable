/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

constexpr float tau = 6.283185307179586f;

struct Selection
{
  Expr chroma, hue, value;

  Selection(const dt::RGB &lab, Expr channel, Expr smooth)
  {
    chroma = sqrt(lab[1] * lab[1] + lab[2] * lab[2]);
    const Expr turns = atan2(lab[2], lab[1]) / tau;
    // smooth mode wraps zero to the first bin, strong mode and the overlay to the last
    hue = select(turns < 0.f || (turns == 0.f && !smooth), turns + 1.f, turns);
    const Expr scale = select(smooth, 1.f / 128.f, 1.f / (128.f * 1.41421356237f));
    value = select(channel == 0, lab[0] / 100.f, channel == 1, chroma * scale, hue);
  }
};

class ColorZones : public Generator<ColorZones>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>[3]> tables{ "tables" };
  Input<int> channel{ "channel" }, smooth{ "smooth" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    for(int i = 0; i < 3; i++) tables[i].dim(0).set_bounds(0, 65536);
    const dt::RGB lab = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    const Selection s(lab, channel, smooth != 0);
    const Expr distance = 1.f - s.chroma / 128.f;
    const Expr weight = select(smooth != 0 && channel == 2, 1.f - distance * distance, 1.f);
    const Expr lightness = lab[0] * pow(2.f, 4.f * weight * (dt::lookup(tables[0], s.value) - .5f));
    const Expr chroma = s.chroma * 2.f * dt::lookup(tables[1], s.value);
    const Expr angle = tau * (s.hue + weight * (dt::lookup(tables[2], s.value) - .5f));
    output(x, y, c) = mux(c, { lightness, cos(angle) * chroma, sin(angle) * chroma, input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

class ColorZonesDisplay : public Generator<ColorZonesDisplay>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> table{ "table" };
  Input<int> channel{ "channel" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    table.dim(0).set_bounds(0, 65536);
    const dt::RGB lab = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    const Selection s(lab, channel, cast<bool>(0));
    const Expr mask = min(4.f * abs(dt::lookup(table, s.value) - .5f), 1.f);
    output(x, y, c) = select(c == 3, mask, input(x, y, c));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorZones, dt_colorzones)
HALIDE_REGISTER_GENERATOR(ColorZonesDisplay, dt_colorzones_display)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
