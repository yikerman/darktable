/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "geometry.h"
#include "warp.h"

namespace
{
using namespace Halide;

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

    dt::schedule_geometry(get_target(), input, output, x, y, c);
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
    dt::schedule_geometry(get_target(), input, output, x, y, c);
  }
};

class CopyWindow : public Generator<CopyWindow>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> dx{ "dx" }, dy{ "dy" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Func source = BoundaryConditions::constant_exterior(input, 0.f);
    output(x, y, c) = source(x + dx, y + dy, c);
    dt::schedule_geometry(get_target(), input, output, x, y, c);
  }
};

class Projective : public Generator<Projective>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> inverse{ "inverse" };
  Input<float> cx{ "cx" }, cy{ "cy" }, scale{ "scale" };
  Input<int> width{ "width" }, lanczos{ "lanczos" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr u = (x + cx) / scale, v = (y + cy) / scale;
    const auto row = [&](int i) {
      return fma(inverse[3*i + 1], v, inverse[3*i] * u) + inverse[3*i + 2];
    };
    const Expr sx = row(0) / row(2) * scale, sy = row(1) / row(2) * scale;
    const Expr value = dt::warp(input, sx, sy, c, width, lanczos != 0);
    output(x, y, c) = select(input.dim(2).extent() == 1, clamp(value, 0.f, 1.f), value);
    dt::schedule_warp(get_target(), input, output, x, y, c, width, lanczos != 0);
  }
};

template<bool Gamma>
class Resample : public Generator<Resample<Gamma>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<int32_t, 2>> x_index{ "x_index" }, y_index{ "y_index" };
  GeneratorInput<Buffer<float, 2>> x_weight{ "x_weight" }, y_weight{ "y_weight" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  static Expr _power(Expr sample, float exponent)
  {
    const Expr value = select(is_nan(sample), -1e6f, max(sample, -1e6f));
    return select(value < 0.f, -1.f, 1.f) * pow(abs(value), exponent);
  }

  void generate()
  {
    Var x, y, c;
    RDom i(0, x_weight.dim(0).extent()), j(0, y_weight.dim(0).extent());
    const Expr sx = input.dim(0).min() + clamp(x_index(i, x), 0, input.dim(0).extent() - 1);
    const Expr sy = input.dim(1).min() + clamp(y_index(j, y), 0, input.dim(1).extent() - 1);
    Func source, rows;
    const Expr sample = input(x, y, c);
    source(x, y, c) = Gamma ? _power(sample, 2.4f) : sample;
    rows(x, y, c) = sum(source(sx, y, c) * x_weight(i, x));
    const Expr value = sum(rows(x, sy, c) * y_weight(j, y));
    if constexpr(Gamma)
      output(x, y, c) = _power(value, 1.f / 2.4f);
    else
      // negative filter lobes can overshoot. Only mask coverage is bounded
      output(x, y, c) = select(input.dim(2).extent() == 1, clamp(value, 0.f, 1.f), value);

    rows.compute_root().reorder(c, x, y);
    if(this->get_target().has_gpu_feature())
    {
      Var xi, yi;
      if constexpr(Gamma)
        source.compute_root().reorder(c, x, y).gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      rows.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
    else
    {
      if constexpr(Gamma)
        source.compute_at(rows, y).reorder(c, x, y);
      rows.parallel(y);
    }
    dt::schedule_geometry(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Reorient, dt_reorient)
HALIDE_REGISTER_GENERATOR(Borders, dt_borders)
HALIDE_REGISTER_GENERATOR(CopyWindow, dt_copy_window)
HALIDE_REGISTER_GENERATOR(Projective, dt_projective)
HALIDE_REGISTER_GENERATOR(Resample<false>, dt_resample)
HALIDE_REGISTER_GENERATOR(Resample<true>, dt_resample_gamma)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
