/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <Halide.h>

namespace
{
using namespace Halide;

template<typename Input, typename Output>
static void _schedule(const Target &target, Input &input, Output &output, Var x, Var y, Var c)
{
  // raster masks and images share the same mapping
  const Expr channels = output.dim(2).extent();
  input.dim(0).set_stride(channels);
  input.dim(2).set_bounds(0, channels).set_stride(1);
  output.dim(0).set_stride(channels);
  output.dim(2).set_min(0).set_stride(1);
  output.reorder(c, x, y);
  if(target.has_gpu_feature())
  {
    Var xi, yi;
    output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
  }
  else
    output.parallel(y);
}

class Reorient : public Generator<Reorient>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> transpose{ "transpose" };
  Input<int> x0{ "x0" }, y0{ "y0" }, dx{ "dx" }, dy{ "dy" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    // the nearest mirror axis can repeat a sample at the edge of a scaled image
    const Expr u = x - output.dim(0).min(), v = y - output.dim(1).min();
    const Expr i = select(transpose != 0, v, u), j = select(transpose != 0, u, v);
    const Expr sx = input.dim(0).min() + x0 + dx * i;
    const Expr sy = input.dim(1).min() + y0 + dy * j;
    output(x, y, c) = input(clamp(sx, input.dim(0).min(), input.dim(0).max()),
                            clamp(sy, input.dim(1).min(), input.dim(1).max()), c);

    _schedule(get_target(), input, output, x, y, c);
  }
};

class Borders : public Generator<Borders>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> left{ "left" }, top{ "top" }, width{ "width" }, height{ "height" };
  Input<int> gap{ "gap" }, outer{ "outer" }, right{ "right" }, bottom{ "bottom" };
  Input<float[3]> color{ "color" }, frame{ "frame" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr u = x - left, v = y - top;
    const Expr image = u >= 0 && u < width && v >= 0 && v < height;
    const Expr inner = u >= -gap && u < width + gap && v >= -gap && v < height + gap;
    const Expr ring = u >= -outer && x < right && v >= -outer && y < bottom && !inner;
    const Expr border = mux(c, { color[0], color[1], color[2], 1.f });
    const Expr line = mux(c, { frame[0], frame[1], frame[2], 1.f });
    // a tile in the padding can have no visible source pixels
    const Expr sx = clamp(u, input.dim(0).min(), input.dim(0).max());
    const Expr sy = clamp(v, input.dim(1).min(), input.dim(1).max());
    output(x, y, c) = select(image, input(sx, sy, c), output.dim(2).extent() == 1, 0.f,
                             ring, line, border);
    _schedule(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Reorient, dt_reorient)
HALIDE_REGISTER_GENERATOR(Borders, dt_borders)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
