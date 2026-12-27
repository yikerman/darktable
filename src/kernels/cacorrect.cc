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
#include <array>

namespace
{
using namespace Halide;
constexpr float epsilon = 1e-5f;
constexpr int block_size = 112;

template <typename Stage>
void
_schedule (const Target &target, Stage stage, Var x, Var y)
{
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      stage.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    stage
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

template <typename Image>
void
_plane (Image &image)
{
  image.dim (2).set_bounds (0, 1).set_stride (1);
}

template <typename Image>
Func
_mosaic (const Image &input, Expr scale, Var x, Var y)
{
  // reflection about a sensor site preserves Bayer parity, including on odd
  // extents
  const Func src = BoundaryConditions::mirror_interior (
      input, { { input.dim (0).min (), input.dim (0).extent () },
               { input.dim (1).min (), input.dim (1).extent () } });
  Func raw;
  raw (x, y) = src (x, y, 0) * scale;
  return raw;
}

class Analyze : public Generator<Analyze>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> filters{ "filters" };
  Input<float> scale{ "scale" };
  Output<Buffer<float, 3>> residual{ "residual" }, statistics{ "statistics" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr left_edge = input.dim (0).min (), top = input.dim (1).min ();
    const Expr width = input.dim (0).extent (),
               height = input.dim (1).extent ();
    Func raw = _mosaic (input, scale, x, y);
    Expr weighted = 0.f, weights = 0.f;
    for (auto [dx, dy] : { std::pair{ 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 } })
      {
        const Expr neighbor = raw (x + dx, y + dy);
        const Expr gradient = epsilon + abs (raw (x - dx, y - dy) - neighbor)
                              + abs (raw (x, y) - raw (x + 2 * dx, y + 2 * dy))
                              + abs (neighbor - raw (x + 3 * dx, y + 3 * dy));
        const Expr w = 1.f / (gradient * gradient);
        weighted += w * (neighbor - raw (x, y));
        weights += w;
      }
    // the sign decides whether to blend the correction, even at saturation
    residual (x, y, c) = select (dt::bayer_color (x, y, filters) == 1, 0.f,
                                 weighted / weights);

    // one Bayer column contains a single non-green color. Accumulate its
    // vertical and horizontal quadratics together before reducing across the
    // block
    RDom rows (0, block_size / 2), columns (0, block_size / 2);
    const Expr row = y * block_size + 2 * rows
                     + (dt::bayer_color (left_edge + x, top, filters) & 1);
    const Expr valid = x < width && row < height;
    const Expr u = left_edge + clamp (x, 0, width - 1),
               v = top + clamp (row, 0, height - 1);
    const Expr delta = -residual (u, v, 0);
    Func column, block;
    column (x, y) = Tuple (0.f, 0.f, 0.f, 0.f, 0.f, 0.f);
    Tuple partial = column (x, y);
    for (int dir = 0; dir < 2; ++dir)
      {
        // offsets along and across the direction of the fitted shift
        auto diff = [&] (int a, int b = 0) -> Expr
          { return residual (u + (dir ? a : b), v + (dir ? b : a), 0); };
        auto rb = [&] (int a, int b = 0) -> Expr
          { return raw (u + (dir ? a : b), v + (dir ? b : a)); };
        auto g = [&] (int a, int b = 0) { return rb (a, b) + diff (a, b); };
        auto high = [&] (int b)
          {
            const Expr p = diff (-4, b), q = diff (0, b), r = diff (4, b);
            return abs (abs (q - r) + abs (p - q) - abs (p - r));
          };
        auto low = [&] (int a)
          {
            const Expr d
                = .25f * (2.f * diff (a) + diff (a + 2) + diff (a - 2));
            const Expr r = .25f * (2.f * rb (a) + rb (a + 2) + rb (a - 2));
            return std::pair{ 2.f * r + d, epsilon + abs (d) };
          };
        const auto [left, dl] = low (-2);
        const auto [right, dr] = low (2);
        const Expr edge
            = abs (.25f * high (0) + .125f * (high (2) + high (-2)));
        const Expr w = edge * (left + right)
                       / (epsilon + .1f * (left + right) + dl + dr);
        const Expr gradient
            = .3125f * (g (1) - g (-1))
              + .09375f * (g (1, 1) - g (-1, 1) + g (1, -1) - g (-1, -1));
        partial[3 * dir] += select (valid, w * delta * delta, 0.f);
        partial[3 * dir + 1] += select (valid, w * gradient * delta, 0.f);
        partial[3 * dir + 2] += select (valid, w * gradient * gradient, 0.f);
      }
    column (x, y) = partial;

    const Expr red_x
        = select (dt::bayer_color (left_edge, top, filters) == 0
                      || dt::bayer_color (left_edge, top + 1, filters) == 0,
                  0, 1);
    block (x, y) = Tuple (std::vector<Expr> (12, 0.f));
    Tuple sums = block (x, y);
    for (int k = 0; k < 12; ++k)
      sums[k] += column (x * block_size + 2 * columns + (red_x ^ (k / 6)),
                         y)[k % 6];
    block (x, y) = sums;
    statistics (c, x, y) = mux (c, Tuple (block (x, y)));

    _plane (input);
    _plane (residual);
    statistics.dim (0).set_bounds (0, 12);
    _schedule (get_target (), raw.compute_root (), x, y);
    _schedule (get_target (), residual.bound (c, 0, 1), x, y);
    _schedule (get_target (), column.compute_root (), x, y);
    _schedule (get_target (), column.update ().reorder (rows, x, y), x, y);
    _schedule (get_target (),
               statistics.bound (c, 0, 12).reorder (c, x, y).unroll (c), x, y);
    block.compute_at (statistics, x);
  }
};

class Apply : public Generator<Apply>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, residual{ "residual" },
      shifts{ "shifts" };
  Input<uint32_t> filters{ "filters" };
  Input<float> scale{ "scale" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr color = dt::bayer_color (x, y, filters);
    const Expr channel = color & 2;

    // express the fitted shift in two-pixel Bayer cells. The fit is bounded
    // by 3.99 pixels
    const Expr bx = (x - input.dim (0).min ()) / block_size,
               by = (y - input.dim (1).min ()) / block_size;
    const Expr dx = .5f * shifts (channel + 1, bx, by);
    const Expr dy = .5f * shifts (channel, bx, by);
    const Expr ix = clamp (cast<int> (floor (dx)), -2, 1),
               iy = clamp (cast<int> (floor (dy)), -2, 1);
    const Expr fx = dx - ix, fy = dy - iy;
    const Expr tx = select (fx >= .5f, 1, 0), ty = select (fy >= .5f, 1, 0);
    const Expr gx = 2.f * fx - tx, gy = 2.f * fy - ty;
    Func raw = _mosaic (input, 1.f / scale, x, y);
    const Expr old = raw (x, y), before = residual (x, y, 0);
    const Expr center = old + before;
    Func green;
    green (x, y) = raw (x, y) + residual (x, y, 0);

    // all four optical samples use the central block's shift, including
    // those across an internal block boundary
    std::array<Expr, 4> differences;
    Expr weighted = 0.f, weights = 0.f;
    for (int k = 0; k < 4; ++k)
      {
        const Expr u = x - 2 * (k & 1), v = y - 2 * (k >> 1);
        // the whole-cell displacement cancels when locating the shifted green
        // sample
        const Expr a = u + tx, b = v + ty;
        const Expr g
            = lerp (lerp (green (a, b), green (a + 1, b), gx),
                    lerp (green (a, b + 1), green (a + 1, b + 1), gx), gy);
        differences[k] = g - raw (u - 2 * ix, v - 2 * iy);
        const Expr w = 1.f / (epsilon + abs (center - g));
        weighted += w * differences[k];
        weights += w;
      }

    const Expr linear = lerp (lerp (differences[0], differences[1], fx),
                              lerp (differences[2], differences[3], fx), fy);
    const Expr candidate = center - linear;
    const Expr after
        = select (abs (candidate - old) < .25f * (candidate + old), linear,
                  weighted / weights);
    const Expr result = select (
        before
            * after<0.f, center - .5f * (before + after), abs (before)> abs (
                after),
        center - after, old);
    output (x, y, c) = select (color == 1, input (x, y, 0), scale * result);

    _plane (input);
    _plane (residual);
    _plane (output);
    shifts.dim (0).set_bounds (0, 4);
    _schedule (get_target (), raw.compute_root (), x, y);
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
  }
};

class AvoidShift : public Generator<AvoidShift>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, corrected{ "corrected" };
  Input<uint32_t> filters{ "filters" };
  dt::Gaussian gaussian;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr left_edge = input.dim (0).min (), top = input.dim (1).min ();
    const Expr width = input.dim (0).extent (),
               height = input.dim (1).extent ();
    // each Bayer row has just one non-green color. Extend a partial
    // pair at the edge with the preceding complete pair
    const Expr first = dt::bayer_color (left_edge, top + c, filters) & 1;
    const Expr u
        = clamp (2 * min (x, (width - 1 - first) / 2) + first, 0, width - 1);
    const Expr v = clamp (2 * min (y, height / 2 - 1) + c, 0, height - 1);
    const Expr original = input (left_edge + u, top + v, 0),
               value = corrected (left_edge + u, top + v, 0);
    Func ratio;
    ratio (x, y, c) = select (value == 0.f && original == 0.f, .5f,
                              clamp (original / value, .5f, 2.f));
    auto limit = [] (Expr a, Expr) { return clamp (a, .1f, 10.f); };
    const Func vertical = gaussian.columns (get_target (), ratio, 0,
                                            (height + 1) / 2, 2, limit);
    const Func blurred = gaussian.columns (get_target (), vertical, 0,
                                           (width + 1) / 2, 2, limit);
    const Expr col = x - left_edge, row = y - top;
    const Expr apply = dt::bayer_color (x, y, filters) != 1 && row >= 2
                       && row < height - 2 && col < width - 2;
    output (x, y, c)
        = corrected (x, y, 0)
          * select (apply, blurred (col / 2, row / 2, row & 1), 1.f);
    _plane (input);
    _plane (corrected);
    _plane (output);
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
  }
};
}

HALIDE_REGISTER_GENERATOR (Analyze, dt_cacorrect_analyze)
HALIDE_REGISTER_GENERATOR (Apply, dt_cacorrect_apply)
HALIDE_REGISTER_GENERATOR (AvoidShift, dt_cacorrect_avoidshift)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
