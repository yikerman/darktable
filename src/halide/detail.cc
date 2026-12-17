/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "scharr.h"

namespace
{
using namespace Halide;

class Scharr : public Generator<Scharr>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[3]> wb{ "wb" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Func pixels = BoundaryConditions::repeat_edge(input);
    Func gray;
    Expr sum = 0.f;
    for(int i = 0; i < 3; ++i)
      sum += max(0.f, pixels(x, y, i) * wb[i]);
    gray(x, y) = sqrt(sum * (1.f / 3.f));

    output(x, y, c) = min(1.f, dt::scharr_gradient(input, gray, x, y) / 16.f);

    dt::interleaved_rgba(input);
    output.dim(0).set_stride(1);
    output.dim(2).set_bounds(0, 1).set_stride(1);
    output.bound(c, 0, 1).reorder(c, x, y).unroll(c);
    gray.compute_root();
    if(get_target().has_gpu_feature())
    {
      Var xi, yi;
      gray.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
    else
    {
      const int lanes = get_target().natural_vector_size<float>();
      gray.vectorize(x, lanes, TailStrategy::GuardWithIf).parallel(y);
      output.vectorize(x, lanes, TailStrategy::GuardWithIf).parallel(y);
    }
  }
};
}

HALIDE_REGISTER_GENERATOR(Scharr, dt_scharr)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
