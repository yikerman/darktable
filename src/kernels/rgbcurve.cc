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
        result[i] = dt::curve (tables[ch], fit, input (x, y, i), 1.f / fit[0]);
      }
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

template <typename Norm> class RGBRatio : public Generator<RGBRatio<Norm>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> table{ "table" };
  GeneratorInput<float[3]> fit{ "fit" };
  Norm norm;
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
    output (x, y, c) = input (x, y, c) * select (c == 3, 1.f, ratio);
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (RGBChannels<3>, dt_rgbcurve)
HALIDE_REGISTER_GENERATOR (RGBChannels<1>, dt_rgbcurve_linked)
HALIDE_REGISTER_GENERATOR (RGBRatio<dt::RGBNorm>, dt_rgbcurve_norm)
HALIDE_REGISTER_GENERATOR (RGBRatio<dt::TRCLuminance>, dt_rgbcurve_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
