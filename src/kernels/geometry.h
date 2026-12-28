/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
template <typename Output>
void
schedule_interleaved (const Halide::Target &target, Output &output,
                      Halide::Var x, Halide::Var y, Halide::Var c)
{
  using namespace Halide;
  output.dim (0).set_stride (output.dim (2).extent ());
  output.dim (2).set_min (0).set_stride (1);
  output.reorder (c, x, y);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    output.parallel (y);
}

template <typename Input, typename Output>
void
schedule_geometry (const Halide::Target &target, Input &input, Output &output,
                   Halide::Var x, Halide::Var y, Halide::Var c)
{
  // raster masks and images share the same mapping
  const auto channels = output.dim (2).extent ();
  input.dim (0).set_stride (channels);
  input.dim (2).set_bounds (0, channels).set_stride (1);
  schedule_interleaved (target, output, x, y, c);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
