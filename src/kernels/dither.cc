/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "noise.h"
#include "pointwise.h"

#include <vector>

namespace
{
using namespace Halide;

static Expr
_quantize (Expr value, Expr steps, Expr step)
{
  // ties belong to the lower level
  return step * ceil (value * steps - .5f);
}

static Expr
_clip (Expr value)
{
  return clamp (value, 0.f, 1.f);
}

static Expr
_gray (const std::vector<Expr> &pixel)
{
  return .30f * pixel[0] + .59f * pixel[1] + .11f * pixel[2];
}

class DitherRandom : public Generator<DitherRandom>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> left{ "left" }, top{ "top" }, width{ "width" };
  Input<float> amplitude{ "amplitude" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr seed = cast<uint32_t> (y - top) * cast<uint32_t> (width)
                      + cast<uint32_t> (x - left);
    Func noise;
    noise (x, y) = dt::tea_noise (seed, 0);
    const Expr value = input (x, y, c) + amplitude * noise (x, y);
    output (x, y, c) = select (c == 3, input (x, y, c), _clip (value));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class DitherQuantize : public Generator<DitherQuantize>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> steps{ "steps" }, step{ "step" };
  Input<int> clip{ "clip" }, gray{ "gray" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr source = input (x, y, c);
    const Expr value = select (clip != 0, _clip (source), source);
    const Expr luma
        = _gray ({ _clip (input (x, y, 0)), _clip (input (x, y, 1)),
                   _clip (input (x, y, 2)) });
    output (x, y, c)
        = select (c == 3, source,
                  _quantize (select (gray != 0, luma, value), steps, step));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class DitherDiffuse : public Generator<DitherDiffuse>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> steps{ "steps" }, step{ "step" };
  Input<int> gray{ "gray" }, paired{ "paired" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr left = input.dim (0).min (), top = input.dim (1).min ();
    const Expr width = input.dim (0).extent (),
               height = input.dim (1).extent ();
    Func error;
    error (x, y) = Tuple (0.f, 0.f, 0.f);

    const auto pixel = [&] (Expr i, Expr j, bool residual)
      {
        const Expr row = j - top;
        const Expr lower = row <= paired && (row & 1) != 0;
        // the paired preview initializes one down-right neighbor twice in each
        // row
        const Expr reset = row <= paired && i == left + select (lower, 2, 1);
        std::vector<Expr> value (3);
        for (int k = 0; k < 3; k++)
          {
            Expr v = _clip (input (i, j, k));
            v += select (reset, 0.f, error (i - 1, j - 1)[k] * (1.f / 16.f));
            v += error (i, j - 1)[k] * (5.f / 16.f);
            const Expr up = error (i + 1, j - 1)[k] * (3.f / 16.f);
            const Expr side = error (i - 1, j)[k] * (7.f / 16.f);
            value[k] = select (lower, v + side + up, v + up + side);
          }
        const Expr luma = _gray (value);
        for (Expr &v : value)
          {
            const Expr q
                = _quantize (select (gray != 0, luma, v), steps, step);
            v = strict_float (residual ? v - q : q);
          }
        return value;
      };

    // in (x+y, y) every predecessor is earlier on at least one axis
    // and no later on either. Tiles on one diagonal are independent
    constexpr int side = 16;
    const Expr rows = (height + side - 1) / side;
    const Expr cols = (width + height - 2) / side + 1;
    RDom r (0, side, 0, side, 0, rows, 0, rows + cols - 1);
    const Expr row = side * r.z + r.y;
    const Expr col = side * (r.w - r.z) + r.x - row;
    r.where (col >= 0 && col < width && row < height);
    const Expr i = left + clamp (col, 0, width - 1),
               j = top + min (row, height - 1);
    error (i, j) = Tuple (pixel (i, j, true));
    auto quantized = pixel (x, y, false);
    quantized.push_back (input (x, y, 3));
    output (x, y, c) = mux (c, quantized);

    const Target device_target = get_target ();
    error.compute_root ()
        .bound (x, left - 1, width + 2)
        .bound (y, top - 1, height + 1);
    error.update ().allow_race_conditions ();
    if (device_target.has_gpu_feature ())
      {
        Var xi, yi;
        RVar lane;
        error.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        error.update ().gpu_tile (r.z, lane, 32, TailStrategy::GuardWithIf);
      }
    else
      {
        error.parallel (y);
        error.update ().parallel (r.z);
      }
    dt::schedule_rgba (device_target, input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (DitherRandom, dt_dither_random)
HALIDE_REGISTER_GENERATOR (DitherQuantize, dt_dither_quantize)
HALIDE_REGISTER_GENERATOR (DitherDiffuse, dt_dither_diffuse)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
