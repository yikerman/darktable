/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class GamutWarning : public Generator<GamutWarning>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, delivery{ "delivery" },
      device{ "device" }, palette{ "palette" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr added = device (x, y, 0);
    const Expr flag = select (added != 0.f, added, delivery (x, y, 0));
    const Expr mark = palette (clamp (cast<int> (flag) - 1, 0, 2), 0, c);
    output (x, y, c) = select (flag == 0.f || c == 3, input (x, y, c), mark);
    dt::interleaved_rgba (palette);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class RawWarning : public Generator<RawWarning>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, position{ "position" };
  Input<Buffer<uint16_t, 3>> raw{ "raw" };
  dt::Sensor sensor;
  Input<int> level{ "level" }, mode{ "mode" }, color{ "color" };
  Input<Buffer<float, 3>> palette{ "palette" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr u = position (x, y, 0), v = position (x, y, 1);
    const Expr i
        = clamp (cast<int> (u), raw.dim (0).min (), raw.dim (0).max ());
    const Expr j
        = clamp (cast<int> (v), raw.dim (1).min (), raw.dim (1).max ());
    const Expr inside = u >= raw.dim (0).min () && u < raw.dim (0).max () + 1
                        && v >= raw.dim (1).min ()
                        && v < raw.dim (1).max () + 1;
    const Expr clipped = inside && cast<int> (raw (i, j, 0)) >= level;
    const Expr site = sensor.color (i, j);
    const Expr value = input (x, y, c);
    const Expr mark = select (mode == 2, select (c == site, 0.f, value),
                              palette (select (mode == 0, site, color), 0, c));
    output (x, y, c) = select (clipped && c != 3, mark, value);
    dt::interleaved_rgba (palette);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (GamutWarning, dt_gamut_warning)
HALIDE_REGISTER_GENERATOR (RawWarning, dt_raw_warning)
