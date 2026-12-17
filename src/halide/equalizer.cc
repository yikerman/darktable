/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "model_grid.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using Image = GeneratorInput<Buffer<float, 3>>;

// the same pre-transform lightness guides both axes and their inverses
template<typename Grid>
static Func _transform(const Target &target, const Grid &grid, const Func &input,
                       const Func &guide, const bool inverse)
{
  Var x, y, c;
  const auto lift = [&](const Func &src, const bool vertical) {
    const int axis = vertical ? 1 : 0;
    const Expr lo = grid.dim(axis).min(), hi = grid.dim(axis).max();
    const Expr p = vertical ? y : x;
    const Expr before = max(lo, p - 1), after = min(hi, p + 1);
    const Expr x0 = vertical ? Expr(x) : before, y0 = vertical ? before : Expr(y);
    const Expr x1 = vertical ? Expr(x) : after, y1 = vertical ? after : Expr(y);
    const Expr w0 = 1.f / (abs(guide(x, y) - guide(x0, y0)) + 1e-5f);
    const Expr w1 = 1.f / (abs(guide(x, y) - guide(x1, y1)) + 1e-5f);
    const auto average = [&](const Func &f) {
      const Expr a = f(x0, y0, c), b = f(x1, y1, c);
      return select(p == lo, b, p == hi, a, (w0 * a + w1 * b) / (w0 + w1));
    };

    // predict odd samples, then update even samples by half the detail
    Func first, result;
    first(x, y, c) = src(x, y, c) - (inverse ? .5f : 1.f) * average(src);
    result(x, y, c) = select((p - lo) % 2 == (inverse ? 0 : 1), first(x, y, c),
                             src(x, y, c) + (inverse ? 1.f : .5f) * average(first));
    return result;
  };
  Func intermediate = lift(input, inverse);
  dt::schedule_channels(target, intermediate, x, y, c, 3);
  return lift(intermediate, !inverse);
}

class Decompose : public Generator<Decompose>
{
public:
  Image input{ "input" };
  Input<int> step{ "step" }, width{ "width" }, height{ "height" };
  Input<float> lightness{ "lightness" }, chroma{ "chroma" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr x0 = input.dim(0).min(), y0 = input.dim(1).min();
    const Expr i = x - x0, j = y - y0;
    Func samples, guide;
    samples(x, y, c) = input(x0 + i * step, y0 + j * step, c);
    // a partial cell on the last row or column has zero guide in the legacy transform
    guide(x, y) = select(i < width && j < height, samples(x, y, 0), 0.f);
    const Func bands = _transform(get_target(), output, samples, guide, false);
    const Expr gain = select(c == 0, lightness, chroma);
    const Expr scale = select((i & 1) != 0, gain, 1.f) * select((j & 1) != 0, gain, 1.f);
    output(x, y, c) = select(c == 3, guide(x, y), scale * bands(x, y, min(c, 2)));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

class Reconstruct : public Generator<Reconstruct>
{
public:
  Image input{ "input" }, coarse{ "coarse" }, original{ "original" };
  Input<int> base{ "base" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr x0 = input.dim(0).min(), y0 = input.dim(1).min();
    const Expr i = x - x0, j = y - y0;
    Func bands, guide;
    bands(x, y, c) = select(base == 0 && ((i | j) & 1) == 0,
                            coarse(x0 + i / 2, y0 + j / 2, c), input(x, y, c));
    guide(x, y) = input(x, y, 3);
    const Func result = _transform(get_target(), input, bands, guide, true);
    output(x, y, c) = select(c == 3, original(x, y, 3), result(x, y, min(c, 2)));
    dt::interleaved_rgba(coarse);
    dt::interleaved_rgba(original);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Decompose, dt_equalizer_decompose)
HALIDE_REGISTER_GENERATOR(Reconstruct, dt_equalizer_reconstruct)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
