/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

Expr
_scaled (Expr value, Expr ratio)
{
  return dt::finite_curve (value * dt::finite_curve (ratio));
}

template <int Curves> class RGBChannels : public Generator<RGBChannels<Curves>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>[Curves]> tables { "tables" };
  GeneratorInput<float[3 * Curves]> coeff{ "coeff" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    for (int i = 0; i < Curves; i++)
      tables[i].dim (0).set_bounds (0, 65536);
    dt::RGB result;
    for (int i = 0; i < 3; i++)
      {
        const int ch = Curves == 1 ? 0 : i;
        const std::array<Expr, 3> fit
            = { coeff[3 * ch], coeff[3 * ch + 1], coeff[3 * ch + 2] };
        result[i] = dt::finite_curve (
            dt::curve (tables[ch], fit, input (x, y, i), 1.f / fit[0]));
      }
    output (x, y, c) = strict_float (
        mux (c, { result[0], result[1], result[2], input (x, y, 3) }));
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

class RGBRatio : public Generator<RGBRatio>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> table{ "table" };
  GeneratorInput<float[3]> fit{ "fit" };
  dt::RGBNorm norm;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    table.dim (0).set_bounds (0, 65536);
    const Expr value
        = norm ({ input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const Expr mapped = dt::curve (table, fit, value, 1.f / fit[0]);
    const Expr ratio = select (value > 0.f, mapped / value, 1.f);
    output (x, y, c) = strict_float (
        select (c == 3, input (x, y, 3), _scaled (input (x, y, c), ratio)));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class RGBSample : public Generator<RGBSample>
{
public:
  Input<float[3]> rgb{ "rgb" };
  dt::LinearLuminance luminance;
  Input<int> channel{ "channel" }, compensate{ "compensate" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var i;
    const Expr y = luminance ({ rgb[0], rgb[1], rgb[2] });
    const Expr value = mux (channel, { rgb[0], rgb[1], rgb[2], y });
    const Expr lightness = dt::xyz_to_lab ({ 0.f, value, 0.f })[0];
    output (i) = select (compensate != 0, lightness / 100.f, value);
    output.dim (0).set_bounds (0, 1);
  }
};

class RGBChart : public Generator<RGBChart>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 2>> knots{ "knots" };
  dt::LinearLuminance luminance;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    knots.dim (0).set_bounds (0, 2);
    knots.dim (1).set_min (0);
    const Expr value = strict_float (
        luminance ({ input (x, y, 0), input (x, y, 1), input (x, y, 2) }));
    auto mapped = dt::chart_curve (knots, value, { x, y });
    const Expr ratio = select (value > 0.f, mapped (x, y) / value, 1.f);
    output (x, y, c) = strict_float (
        select (c == 3, input (x, y, 3), _scaled (input (x, y, c), ratio)));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
    mapped.compute_at (output, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (RGBChannels<3>, dt_rgbcurve)
HALIDE_REGISTER_GENERATOR (RGBChannels<1>, dt_rgbcurve_linked)
HALIDE_REGISTER_GENERATOR (RGBRatio, dt_rgbcurve_norm)
HALIDE_REGISTER_GENERATOR (RGBSample, dt_rgbcurve_sample)
HALIDE_REGISTER_GENERATOR (RGBChart, dt_rgbcurve_chart)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
