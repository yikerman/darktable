/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"

namespace
{
using namespace Halide;

class Temperature : public Generator<Temperature>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[4]> coeffs{ "coeffs" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr channels = output.dim (2).extent ();
    const Expr color = select (sensor.filters == 0, c, sensor.color (x, y));
    output (x, y, c)
        = input (x, y, c)
          * mux (color, { coeffs[0], coeffs[1], coeffs[2], coeffs[3] });
    input.dim (0).set_stride (channels);
    input.dim (2).set_bounds (0, channels).set_stride (1);
    output.dim (0).set_stride (channels);
    output.dim (2).set_min (0).set_stride (1);
    output.reorder (c, x, y);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
  }
};
}

HALIDE_REGISTER_GENERATOR (Temperature, dt_temperature)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
