/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    Based on RawTherapee's CA_correct_RT.cc
    Copyright (C) 2008-2010 Emil Martinec <ejmartin@uchicago.edu>
    Copyright (C) 2018 Ingo Weyrich <heckflosse67@gmx.de>

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "gaussian.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
constexpr float epsilon = 1e-5f;
constexpr int block_size = 112;

template<typename Stage>
void _schedule(const Target &target, Stage stage, Var x, Var y)
{
  if(target.has_gpu_feature())
  {
    Var xi, yi;
    stage.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
  }
  else
    stage.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
}

template<typename Image>
void _plane(Image &image)
{
  image.dim(2).set_bounds(0, 1).set_stride(1);
}

// the original corner padding samples eight sites farther in on the top and left
Expr _mirror(Expr x, Expr extent, Expr corner)
{
  return clamp(select(x < 0, select(corner, 8, 0) - x, x >= extent, 2*extent - 2 - x, x),
               0, extent - 1);
}

template<typename Image>
Func _mosaic(const Image &input, Expr filters, Expr scale, Var x, Var y)
{
  const Expr width = input.dim(0).extent(), height = input.dim(1).extent();
  const Expr u = _mirror(x, width, y < 0 || y >= height);
  const Expr v = _mirror(y, height, x < 0 || x >= width);
  // the bottom and right strips start with CFA phase zero, even on an odd sensor
  const Expr phase = dt::bayer_color(select(x >= width, x - width, x),
                                     select(y >= height, y - height, y), filters);
  Func raw;
  raw(x, y) = select(phase == dt::bayer_color(x, y, filters), input(u, v, 0) * scale, 0.f);
  return raw;
}

class Analyze : public Generator<Analyze>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> filters{ "filters" };
  Input<float> scale{ "scale" };
  Output<Buffer<float, 3>> residual{ "residual" }, statistics{ "statistics" };

  void generate()
  {
    Var x, y, c;
    const Expr width = input.dim(0).extent(), height = input.dim(1).extent();
    Func raw = _mosaic(input, filters, scale, x, y);
    Expr weighted = 0.f, weights = 0.f;
    for(auto [dx, dy] : { std::pair{0, -1}, {0, 1}, {-1, 0}, {1, 0} })
    {
      const Expr neighbor = raw(x+dx, y+dy);
      const Expr gradient = epsilon + abs(raw(x-dx, y-dy) - neighbor)
                           + abs(raw(x, y) - raw(x+2*dx, y+2*dy))
                           + abs(neighbor - raw(x+3*dx, y+3*dy));
      const Expr w = 1.f / (gradient * gradient);
      weighted += w * (neighbor - raw(x, y));
      weights += w;
    }
    // the sign decides whether to blend the correction, even at saturation
    residual(x, y, c) = select(dt::bayer_color(x, y, filters) == 1, 0.f, weighted / weights);

    // one Bayer column contains a single non-green color. Accumulate its
    // vertical and horizontal quadratics together before reducing across the block
    RDom rows(0, block_size/2), columns(0, block_size/2);
    const Expr row = y * block_size + 2*rows + (dt::bayer_color(x, 0, filters) & 1);
    const Expr valid = x < width && row < height;
    const Expr u = clamp(x, 0, width-1), v = clamp(row, 0, height-1);
    const Expr delta = -residual(u, v, 0);
    Func column, block;
    column(x, y) = Tuple(0.f, 0.f, 0.f, 0.f, 0.f, 0.f);
    Tuple partial = column(x, y);
    for(int dir = 0; dir < 2; ++dir)
    {
      // offsets along and across the direction of the fitted shift
      auto diff = [&](int a, int b = 0) -> Expr {
        return residual(u + (dir ? a : b), v + (dir ? b : a), 0);
      };
      auto rb = [&](int a, int b = 0) -> Expr {
        return raw(u + (dir ? a : b), v + (dir ? b : a));
      };
      auto g = [&](int a, int b = 0) { return rb(a,b) + diff(a,b); };
      auto high = [&](int b) {
        const Expr p = diff(-4,b), q = diff(0,b), r = diff(4,b);
        return abs(abs(q-r) + abs(p-q) - abs(p-r));
      };
      auto low = [&](int a) {
        const Expr d = .25f * (2.f*diff(a) + diff(a+2) + diff(a-2));
        const Expr r = .25f * (2.f*rb(a) + rb(a+2) + rb(a-2));
        return std::pair{2.f*r + d, epsilon + abs(d)};
      };
      const auto [left, dl] = low(-2);
      const auto [right, dr] = low(2);
      const Expr edge = abs(.25f * high(0) + .125f * (high(2) + high(-2)));
      const Expr w = edge * (left + right) / (epsilon + .1f * (left + right) + dl + dr);
      const Expr gradient = .3125f * (g(1) - g(-1))
                          + .09375f * (g(1,1) - g(-1,1) + g(1,-1) - g(-1,-1));
      partial[3*dir] += select(valid, w * delta * delta, 0.f);
      partial[3*dir+1] += select(valid, w * gradient * delta, 0.f);
      partial[3*dir+2] += select(valid, w * gradient * gradient, 0.f);
    }
    column(x, y) = partial;

    const Expr red_x = select(dt::bayer_color(0, 0, filters) == 0
                              || dt::bayer_color(0, 1, filters) == 0, 0, 1);
    block(x, y) = Tuple(std::vector<Expr>(12, 0.f));
    Tuple sums = block(x, y);
    for(int k = 0; k < 12; ++k)
      sums[k] += column(x * block_size + 2*columns + (red_x ^ (k/6)), y)[k%6];
    block(x, y) = sums;
    statistics(x, y, c) = mux(c, Tuple(block(x, y)));

    _plane(input);
    _plane(residual);
    statistics.dim(0).set_stride(12);
    statistics.dim(2).set_bounds(0, 12).set_stride(1);
    _schedule(get_target(), raw.compute_root(), x, y);
    _schedule(get_target(), residual.bound(c, 0, 1), x, y);
    _schedule(get_target(), column.compute_root(), x, y);
    _schedule(get_target(), column.update().reorder(rows, x, y), x, y);
    _schedule(get_target(), statistics.bound(c, 0, 12).reorder(c, x, y).unroll(c), x, y);
    block.compute_at(statistics, x);
  }
};

class Apply : public Generator<Apply>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, residual{ "residual" }, shifts{ "shifts" };
  Input<uint32_t> filters{ "filters" };
  Input<float> scale{ "scale" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr width = input.dim(0).extent(), height = input.dim(1).extent();
    const Expr color = dt::bayer_color(x, y, filters);
    const Expr channel = color & 2;
    const Expr dx = shifts(x/block_size, y/block_size, channel+1);
    const Expr dy = shifts(x/block_size, y/block_size, channel);
    const Expr sx = select(dx > 0.f, 1, -1), sy = select(dy > 0.f, 1, -1);
    const Expr tx = cast<int>(dx), ty = cast<int>(dy);
    const Expr fx = abs(dx - tx), fy = abs(dy - ty);
    Func raw = _mosaic(input, filters, 1.f/scale, x, y);
    const Expr old = raw(x, y), before = residual(x, y, 0);
    const Expr center = old + before;
    auto at = [&](Expr u, Expr v) {
      const Expr px = _mirror(u, width, v < 0 || v >= height);
      const Expr py = _mirror(v, height, u < 0 || u >= width);
      return raw(px, py) + residual(px, py, 0);
    };

    // all four optical samples use the central block's shift, including
    // those across an internal block boundary
    Expr differences[4], weighted = 0.f, weights = 0.f;
    for(int k = 0; k < 4; ++k)
    {
      const Expr u = x - 2*sx*(k&1), v = y - 2*sy*(k>>1);
      const Expr a = u + tx, b = v + ty;
      const Expr g = lerp(lerp(at(a, b), at(a+sx, b), fx),
                          lerp(at(a, b+sy), at(a+sx, b+sy), fx), fy);
      differences[k] = g - raw(u, v);
      const Expr w = 1.f / (epsilon + abs(center - g));
      weighted += w * differences[k];
      weights += w;
    }

    const Expr linear = lerp(lerp(differences[0], differences[1], .5f*fx),
                             lerp(differences[2], differences[3], .5f*fx), .5f*fy);
    const Expr candidate = center - linear;
    const Expr after = select(abs(candidate - old) < .25f * (candidate + old), linear, weighted/weights);
    const Expr result = select(before * after < 0.f, center - .5f * (before + after),
                               abs(before) > abs(after), center - after, old);
    output(x, y, c) = select(color == 1, input(x, y, 0), scale * result);

    _plane(input);
    _plane(residual);
    _plane(output);
    dt::interleaved_rgba(shifts);
    _schedule(get_target(), raw.compute_root(), x, y);
    _schedule(get_target(), output.bound(c, 0, 1), x, y);
  }
};

class AvoidShift : public Generator<AvoidShift>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, corrected{ "corrected" };
  Input<uint32_t> filters{ "filters" };
  dt::Gaussian gaussian;
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr width = input.dim(0).extent(), height = input.dim(1).extent();
    // each Bayer row has just one non-green color. Extend a partial
    // pair at the edge with the preceding complete pair
    const Expr first = dt::bayer_color(0, c, filters) & 1;
    const Expr u = clamp(2*min(x, (width-1-first)/2) + first, 0, width-1);
    const Expr v = clamp(2*min(y, height/2-1) + c, 0, height-1);
    const Expr original = input(u, v, 0), value = corrected(u, v, 0);
    Func ratio;
    ratio(x, y, c) = select(value == 0.f && original == 0.f, .5f, clamp(original/value, .5f, 2.f));
    auto limit = [](Expr a, Expr) { return clamp(a, .1f, 10.f); };
    const Func vertical = gaussian.columns(get_target(), ratio, 0, (height+1)/2, 2, limit);
    const Func blurred = gaussian.columns(get_target(), vertical, 0, (width+1)/2, 2, limit);
    const Expr apply = dt::bayer_color(x, y, filters) != 1 && y >= 2 && y < height-2 && x < width-2;
    output(x, y, c) = corrected(x, y, 0) * select(apply, blurred(x/2, y/2, y&1), 1.f);
    _plane(input);
    _plane(corrected);
    _plane(output);
    _schedule(get_target(), output.bound(c, 0, 1), x, y);
  }
};
}

HALIDE_REGISTER_GENERATOR(Analyze, dt_cacorrect_analyze)
HALIDE_REGISTER_GENERATOR(Apply, dt_cacorrect_apply)
HALIDE_REGISTER_GENERATOR(AvoidShift, dt_cacorrect_avoidshift)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
