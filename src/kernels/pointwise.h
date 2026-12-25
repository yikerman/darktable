/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
template <typename Image>
void
interleaved_rgba (Image &image)
{
  image.dim (0).set_stride (4);
  image.dim (2).set_bounds (0, 4).set_stride (1);
}

template <typename Input, typename Output>
void
schedule_rgba (const Halide::Target &target, Input &input, Output &output,
               Halide::Var x, Halide::Var y, Halide::Var c)
{
  using namespace Halide;
  interleaved_rgba (input);
  interleaved_rgba (output);
  output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    output
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
