/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "reduction.h"

namespace
{
using namespace Halide;

class InvalidCoverage : public Generator<InvalidCoverage>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<int, 1>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    input.dim (2).set_bounds (0, 1).set_stride (1);
    Func invalid;
    const Expr sample = input (x, y, 0);
    invalid (x, y, c)
        = select (is_nan (sample) || sample < 0.f || sample > 1.f, 1, 0);
    const auto sum = dt::sum_channels (get_target (), input, invalid, 1);
    output (c) = sum (c);
    output.dim (0).set_bounds (0, 1);
    if (get_target ().has_gpu_feature ())
      output.gpu_single_thread ();
  }
};
}

HALIDE_REGISTER_GENERATOR (InvalidCoverage, dt_invalid_coverage)
