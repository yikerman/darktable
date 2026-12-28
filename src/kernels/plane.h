/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
inline void
schedule_plane (const Halide::Target &target,
                Halide::GeneratorOutput<Halide::Buffer<float, 3>> &plane,
                Halide::Var x, Halide::Var y, Halide::Var c)
{
  using namespace Halide;
  plane.dim (2).set_bounds (0, 1).set_stride (1);
  plane.bound (c, 0, 1).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      plane.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    plane
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}
}
