/*
    This file is part of darktable,
    Copyright (C) 2017-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "guided_filter.h"
#include "pointwise.h"
#include "reduction.h"

#include <cmath>

namespace
{
using namespace Halide;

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
Func
_box_extreme (const Target &target, const Image &image, Func src, Expr radius,
              bool largest)
{
  Var x, y;
  RDom r (-radius, 2 * radius + 1);
  Func rows, result;
  const Expr a
      = src (clamp (x + r, image.dim (0).min (), image.dim (0).max ()), y);
  rows (x, y) = largest ? maximum (a) : minimum (a);
  const Expr b
      = rows (x, clamp (y + r, image.dim (1).min (), image.dim (1).max ()));
  result (x, y) = largest ? maximum (b) : minimum (b);
  _schedule (target, rows.compute_root (), x, y);
  _schedule (target, result.compute_root (), x, y);
  return result;
}

template <typename Image>
void
_pair (Image &image)
{
  image.dim (0).set_bounds (0, 2).set_stride (1);
  image.dim (1).set_min (0).set_stride (2);
  image.dim (2).set_min (0);
}

class HazeChannels : public Generator<HazeChannels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> radius{ "radius" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr ix = x + input.dim (0).min ();
    const Expr iy = y + input.dim (1).min ();
    const Expr r = input (ix, iy, 0), g = input (ix, iy, 1),
               b = input (ix, iy, 2);
    Func darkest;
    darkest (x, y) = min (input (x, y, 0), input (x, y, 1), input (x, y, 2));
    const Func dark
        = _box_extreme (get_target (), input, darkest, radius, false);
    output (c, x, y) = select (c == 0, dark (ix, iy), r + g + b);
    dt::interleaved_rgba (input);
    _pair (output);
    _schedule (get_target (),
               output.bound (c, 0, 2).reorder (c, x, y).unroll (c), x, y);
  }
};

// flipping the sign bit of nonnegative floats and complementing negatives
// orders their unsigned keys, including negative values and highlights
template <typename Image>
Expr
_percentile (const Target &target, const Image &samples, int channel,
             Expr threshold)
{
  const Expr sign = cast<uint32_t> (1) << 31;
  const Expr all = cast<uint32_t> (-1);
  Expr prefix = cast<uint32_t> (0), rank;
  for (int shift = 24; shift >= 0; shift -= 8)
    {
      RDom r (0, samples.dim (1).extent (), 0, samples.dim (2).extent ());
      const Expr bits = reinterpret<uint32_t> (samples (channel, r.x, r.y));
      const Expr key = bits ^ select ((bits & sign) != 0, all, sign);
      if (channel)
        r.where (samples (0, r.x, r.y) >= threshold);
      if (shift < 24)
        r.where ((key & (all << (shift + 8))) == prefix);
      Var i;
      Func bins ("bins");
      bins (i) = 0;
      bins ((cast<int> (key) >> shift) % 256) += 1;

      // each digit narrows the population and leaves a rank within the chosen
      // bin
      RDom b (0, 256);
      if (shift == 24)
        {
          const Expr count = sum (bins (b));
          rank = count / 20 * 19 + count % 20 * 19 / 20;
        }
      Func digit ("digit");
      digit () = Tuple (rank, 0, 0);
      const Expr remaining = digit ()[0];
      digit () = Tuple (remaining - bins (b),
                        select (remaining >= 0, b, digit ()[1]),
                        select (remaining >= 0, remaining, digit ()[2]));
      prefix = prefix | (cast<uint32_t> (digit ()[1]) << shift);
      rank = digit ()[2];

      bins.compute_root ().bound (i, 0, 256);
      digit.compute_root ();
      if (target.has_gpu_feature ())
        {
          dt::schedule_histogram (target, bins, i, r);
          digit.gpu_single_thread ();
          digit.update ().gpu_single_thread ();
        }
    }
  return reinterpret<float> (prefix
                             ^ select ((prefix & sign) != 0, sign, all));
}

class HazeAnalysis : public Generator<HazeAnalysis>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, samples{ "samples" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    const Target device_target = get_target ();
    dt::interleaved_rgba (input);
    _pair (samples);
    const Expr haze = _percentile (device_target, samples, 0, 0.f);
    const Expr brightness = _percentile (device_target, samples, 1, haze);

    Var x, y, c;
    RDom rx (input.dim (0).min (), input.dim (0).extent ());
    RDom ry (input.dim (1).min (), input.dim (1).extent ());
    const Expr sx = x - input.dim (0).min ();
    const Expr sy = ry - input.dim (1).min ();
    const Expr selected
        = samples (0, sx, sy) >= haze && samples (1, sx, sy) >= brightness;
    Func column ("column"), total ("total");
    column (x, c)
        = sum (select (selected, select (c == 3, 1.f, input (x, ry, c)), 0.f));
    total (c) = sum (column (rx, c));
    const Expr depth
        = select (haze > 0.f, -1.125f * log (haze), .5f * std::log (FLT_MAX));
    output (x, y, c) = select (c == 3, depth, total (c) / total (3));

    column.compute_root ().bound (c, 0, 4).reorder (c, x).unroll (c);
    total.compute_root ().bound (c, 0, 4).unroll (c);
    dt::interleaved_rgba (output);
    output.dim (0).set_bounds (0, 1);
    output.dim (1).set_bounds (0, 1);
    output.bound (c, 0, 4).unroll (c);
    if (device_target.has_gpu_feature ())
      {
        Var xi;
        column.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        total.gpu_single_thread ();
        output.gpu_single_thread ();
      }
    else
      column
          .vectorize (x, device_target.natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (x);
  }
};

class HazeRemoval : public Generator<HazeRemoval>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, atmosphere{ "atmosphere" };
  Input<int> radius{ "radius" }, guide_radius{ "guide_radius" };
  Input<float> strength{ "strength" }, distance{ "distance" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::interleaved_rgba (atmosphere);
    Func guide, transmission;
    guide (x, y, c) = input (x, y, c);
    const Expr m = min (input (x, y, 0) / atmosphere (0, 0, 0),
                        input (x, y, 1) / atmosphere (0, 0, 1),
                        input (x, y, 2) / atmosphere (0, 0, 2));
    transmission (x, y) = 1.f - strength * m;
    const Func dilated
        = _box_extreme (get_target (), input, transmission, radius, true);
    const Func closed
        = _box_extreme (get_target (), input, dilated, radius, false);
    const Func filtered
        = dt::guided_filter (get_target (), input, guide, closed, guide_radius,
                             std::sqrt (.025f), 1.f, -FLT_MAX, FLT_MAX);
    const Expr floor
        = clamp (exp (-distance * atmosphere (0, 0, 3)), 1.f / 1024.f, 1.f);
    const Expr t = select (is_nan (filtered (x, y)), floor,
                           max (filtered (x, y), floor));
    const Expr a = atmosphere (0, 0, c);
    output (x, y, c)
        = select (c == 3, input (x, y, c), (input (x, y, c) - a) / t + a);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (HazeChannels, dt_haze_channels)
HALIDE_REGISTER_GENERATOR (HazeAnalysis, dt_haze_analysis)
HALIDE_REGISTER_GENERATOR (HazeRemoval, dt_hazeremoval)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
