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
      device{ "device" };
  Input<int> scheme{ "scheme" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr added = device (x, y, 0);
    const Expr flag = select (added != 0.f, added, delivery (x, y, 0));
    // device values from develop/pixelpipe_hb.c:2430-2433
    const Expr gray = select (flag == 1.f, 0.f, flag == 2.f, 1.f, .5f);
    const Expr rgb = select (flag == 1.f, c == 0, flag == 2.f, c == 2, c != 0);
    const Expr pastel = select (flag == 1.f, mux (c, { .371f, .434f, .934f }),
                                flag == 2.f, mux (c, { .512f, .934f, .371f }),
                                mux (c, { .934f, .700f, .371f }));
    const Expr mark
        = select (scheme == 0, gray, scheme == 1, cast<float> (rgb), pastel);
    output (x, y, c) = select (flag == 0.f || c == 3, input (x, y, c), mark);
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
    const Expr mark
        = select (mode == 2, select (c == site, 0.f, value),
                  cast<float> (c == select (mode == 0, site, color)));
    output (x, y, c) = select (clipped && c != 3, mark, value);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (GamutWarning, dt_gamut_warning)
HALIDE_REGISTER_GENERATOR (RawWarning, dt_raw_warning)
