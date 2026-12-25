/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "rgb_norms.h"

#include <cfloat>
#include <type_traits>

namespace
{
using namespace Halide;

struct Channels
{
  GeneratorInput<int> first{ "first" }, count{ "count" };
};

template <typename Measure>
class RGBLevelsMeasure : public Generator<RGBLevelsMeasure<Measure>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int[4]> box{ "box" };
  Measure measure;
  GeneratorOutput<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    dt::interleaved_rgba (input);
    Var x, k;
    RDom rx (input.dim (0).min () + box[0], box[2] - box[0] + 1);
    const Expr top = input.dim (1).min () + box[1],
               height = box[3] - box[1] + 1;
    Expr value, valid = cast<bool> (true);
    if constexpr (std::is_same_v<Measure, Channels>)
      {
        RDom r (top, height, measure.first, measure.count);
        value = input (x, r.x, r.y);
      }
    else
      {
        RDom y (top, height);
        dt::RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
        // only max RGB ignores individual NaN channels, as in fmaxf
        for (Expr &v : rgb)
          {
            valid = valid && !is_nan (v);
            v = select (is_nan (v), -FLT_MAX, v);
          }
        if constexpr (std::is_same_v<Measure, dt::RGBNorm>)
          valid = valid || measure.method == 2;
        value = measure (rgb);
      }

    value = strict_float (value);
    valid = valid && value >= 0.f && !is_nan (value);
    Func range, column;
    range (x) = Tuple (FLT_MAX, -FLT_MAX);
    range (x) = Tuple (min (range (x)[0], select (valid, value, FLT_MAX)),
                       max (range (x)[1], select (valid, value, -FLT_MAX)));
    column (x) = range (x);
    output (k)
        = mux (k, { minimum (column (rx)[0]), maximum (column (rx)[1]) });
    output.dim (0).set_bounds (0, 2);
    output.bound (k, 0, 2).unroll (k);
    column.compute_root ();
    if (this->get_target ().has_gpu_feature ())
      {
        Var xi;
        column.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        range.compute_at (column, xi);
        output.gpu_single_thread ();
      }
    else
      {
        column.parallel (x);
        range.compute_at (column, x);
      }
  }
};

class RGBLevels : public Generator<RGBLevels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[3]> black{ "black" }, range{ "range" }, gamma{ "gamma" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::RGB result;
    for (int i = 0; i < 3; i++)
      result[i] = dt::levels (input (x, y, i), black[i], range[i], gamma[i]);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

template <typename Norm>
class RGBLevelsRatio : public Generator<RGBLevelsRatio<Norm>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float> black{ "black" }, range{ "range" }, gamma{ "gamma" };
  Norm norm;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr value
        = norm ({ input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const Expr mapped = dt::levels (value, black, range, gamma);
    const Expr ratio = select (value > black, mapped / value, 0.f);
    output (x, y, c) = input (x, y, c) * ratio;
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (RGBLevels, dt_rgblevels)
HALIDE_REGISTER_GENERATOR (RGBLevelsRatio<dt::RGBNorm>, dt_rgblevels_norm)
HALIDE_REGISTER_GENERATOR (RGBLevelsRatio<dt::TRCLuminance>, dt_rgblevels_trc)
HALIDE_REGISTER_GENERATOR (RGBLevelsMeasure<Channels>, dt_rgblevels_measure)
HALIDE_REGISTER_GENERATOR (RGBLevelsMeasure<dt::RGBNorm>,
                           dt_rgblevels_measure_norm)
HALIDE_REGISTER_GENERATOR (RGBLevelsMeasure<dt::TRCLuminance>,
                           dt_rgblevels_measure_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
