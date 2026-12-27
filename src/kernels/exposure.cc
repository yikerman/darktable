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

class Exposure : public Generator<Exposure>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> offset{ "offset" }, scale{ "scale" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr value = input (x, y, c);
    output (x, y, c) = select (c == 3, value, (value - offset) * scale);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class ExposureSpot : public Generator<ExposureSpot>
{
public:
  Input<float[3]> rgb{ "rgb" }, luminance{ "luminance" };
  Input<float> adjustment{ "adjustment" }, target{ "lightness" };
  Output<Buffer<float, 1>> sample{ "sample" };

  void
  generate ()
  {
    Var c;
    const Expr y = rgb[0] * luminance[0] + rgb[1] * luminance[1]
                   + rgb[2] * luminance[2];
    const Expr goal = dt::lab_to_xyz ({ target, 0.f, 0.f })[1];
    const Expr correction = select (y > 1e-5f && goal > 1e-5f,
                                    log (goal / y) / std::log (2.f), 0.f);
    const Expr exposed = y * pow (2.f, adjustment);
    sample (c) = mux (
        c, { dt::xyz_to_lab ({ 0.f, y, 0.f })[0],
             clamp (dt::xyz_to_lab ({ 0.f, exposed, 0.f })[0], 0.f, 100.f),
             dt::encode_srgb (clamp (y, 0.f, 1.f)), dt::encode_srgb (goal),
             correction, select (y > 1e-5f && goal > 1e-5f, 1.f, 0.f) });
    sample.dim (0).set_bounds (0, 6);
  }
};
}

HALIDE_REGISTER_GENERATOR (ExposureSpot, dt_exposure_spot)
HALIDE_REGISTER_GENERATOR (Exposure, dt_exposure)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
