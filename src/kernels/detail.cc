/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fast_math.h"
#include "pointwise.h"
#include "scharr_gradient.h"

#include <cmath>

namespace
{
using namespace Halide;

template <typename Output>
void
_schedule (const Target &target, Func values, Output &output, Var x, Var y,
           Var c)
{
  output.dim (0).set_stride (1);
  output.dim (2).set_bounds (0, 1).set_stride (1);
  output.bound (c, 0, 1).reorder (c, x, y).unroll (c);
  values.compute_root ();
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      values.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    {
      const int lanes = target.natural_vector_size<float> ();
      values.vectorize (x, lanes, TailStrategy::GuardWithIf).parallel (y);
      output.vectorize (x, lanes, TailStrategy::GuardWithIf).parallel (y);
    }
}

class Scharr : public Generator<Scharr>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[3]> wb{ "wb" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func pixels = BoundaryConditions::repeat_edge (input);
    Func gray;
    Expr sum = 0.f;
    for (int i = 0; i < 3; ++i)
      sum += max (0.f, pixels (x, y, i) * wb[i]);
    gray (x, y) = sqrt (sum * (1.f / 3.f));

    output (x, y, c)
        = min (1.f, dt::scharr_gradient (input, gray, x, y) / 16.f);

    dt::interleaved_rgba (input);
    _schedule (get_target (), gray, output, x, y, c);
  }
};

class DetailMask : public Generator<DetailMask>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> threshold{ "threshold" };
  Input<int> detail{ "detail" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func weights;
    const Expr exponent
        = 16.f - 16.f * input (x, y, 0) / max (1e-7f, threshold);
    const Expr blend = 1.f / (1.f + dt::approx_exp (exponent));
    weights (x, y) = select (detail != 0, blend, 1.f - blend);

    // sigma 2, truncated at radius 4.5, with zero outside the sensor
    const Region bounds
        = { { input.dim (0).min (), input.dim (0).extent () },
            { input.dim (1).min (), input.dim (1).extent () } };
    const Func coverage
        = BoundaryConditions::constant_exterior (weights, 0.f, bounds);
    Expr value = 0.f;
    float norm = 0.f;
    for (int j = -4; j <= 4; ++j)
      for (int i = -4; i <= 4; ++i)
        {
          const int radius2 = i * i + j * j;
          if (radius2 > 20)
            continue;
          const float w = std::exp (-radius2 / 8.f);
          value += w * coverage (x + i, y + j);
          norm += w;
        }
    output (x, y, c) = clamp (value / norm, 0.f, 1.f);
    input.dim (2).set_bounds (0, 1).set_stride (1);
    _schedule (get_target (), weights, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Scharr, dt_scharr)
HALIDE_REGISTER_GENERATOR (DetailMask, dt_detail_mask)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
