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
schedule_channels (const Halide::Target &device_target, Image &image,
                   Halide::Var x, Halide::Var y, Halide::Var c, int channels)
{
  using namespace Halide;
  image.compute_root ().bound (c, 0, channels).reorder (c, x, y).unroll (c);
  if (device_target.has_gpu_feature ())
    {
      Var xi, yi;
      image.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    image
        .vectorize (x, device_target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

// the model lives on its own grid, anchored to the first sample of the full
// image
struct ModelGrid
{
  Halide::GeneratorInput<int> width{ "width" }, height{ "height" };

  struct Axis
  {
    Halide::Expr size;
    int
    min () const
    {
      return 0;
    }
    Halide::Expr
    extent () const
    {
      return size;
    }
  };

  Axis
  dim (int i) const
  {
    return { i == 0 ? width : height };
  }
};

template <typename Source, typename Destination>
Halide::Func
resize_grid (Halide::Func image, const Source &src, const Destination &dst)
{
  using namespace Halide;
  Var x, y, c;
  const auto position = [&] (Var i, int axis)
    {
      return (i - dst.dim (axis).min ())
             * (cast<float> (src.dim (axis).extent ())
                / dst.dim (axis).extent ());
    };
  const Expr u = position (x, 0), v = position (y, 1);
  const Expr xmax = src.dim (0).extent () - 1,
             ymax = src.dim (1).extent () - 1;
  const Expr x0 = clamp (cast<int> (u), 0, xmax),
             y0 = clamp (cast<int> (v), 0, ymax);
  const Expr x1 = min (x0 + 1, xmax), y1 = min (y0 + 1, ymax);
  const auto sample = [&] (Expr col, Expr row)
    { return image (src.dim (0).min () + col, src.dim (1).min () + row, c); };
  const Expr top = lerp (sample (x0, y0), sample (x1, y0), u - x0);
  const Expr bottom = lerp (sample (x0, y1), sample (x1, y1), u - x0);
  Func result;
  result (x, y, c) = lerp (top, bottom, v - y0);
  return result;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
