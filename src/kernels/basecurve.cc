/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bspline.h"
#include "fast_math.h"
#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

static void
_schedule (const Target &target, auto &input, auto &output, Var x, Var y,
           Var c)
{
  if (target.has_gpu_feature ())
    return dt::schedule_rgba (target, input, output, x, y, c);
  // vectorize across channels so that scalar tails cannot change Laplacian
  // cancellation when the same sample belongs to a narrower tile
  dt::interleaved_rgba (input);
  dt::interleaved_rgba (output);
  output.bound (c, 0, 4).reorder (c, x, y).vectorize (c).parallel (y);
}

struct Channels
{
};

template <typename Norm> class BaseCurve : public Generator<BaseCurve<Norm>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> table{ "table" };
  GeneratorInput<float[3]> fit{ "fit" };
  GeneratorInput<float> gain{ "gain" };
  Norm norm;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    table.dim (0).set_bounds (0, 65536);
    const Expr sample = input (x, y, c);
    Expr mapped;
    if constexpr (std::is_same_v<Norm, Channels>)
      mapped = dt::curve (table, fit, gain * sample);
    else
      {
        const Expr value
            = gain
              * norm ({ input (x, y, 0), input (x, y, 1), input (x, y, 2) });
        const Expr ratio = select (
            value > 0.f, gain * dt::curve (table, fit, value) / value, 1.f);
        mapped = dt::finite_curve (ratio) * sample;
      }
    output (x, y, c) = strict_float (
        select (c == 3, sample, max (dt::finite_curve (mapped), 0.f)));
    _schedule (this->get_target (), input, output, x, y, c);
  }
};

using Image = GeneratorInput<Buffer<float, 3>>;

static Func
_blur (const Func &src, const Image &fine)
{
  Var x, y, c;
  // reflection repeats the last sample but skips the first
  const auto reflect = [&] (Expr p, int axis)
    {
      const Expr lo = fine.dim (axis).min (),
                 last = fine.dim (axis).extent () - 1;
      return lo + clamp (min (max (-p, p), 2 * last + 1 - p), 0, last);
    };
  Func edge, horizontal, blurred;
  edge (x, y, c) = src (reflect (x, 0), reflect (y, 1), c);
  horizontal (x, y, c) = dt::binomial5 (edge, x, y, c, 1, 0);
  blurred (x, y, c) = dt::binomial5 (horizontal, x, y, c, 0, 1);
  return blurred;
}

class Reduce : public Generator<Reduce>
{
public:
  Image input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func blurred = _blur (input, input);
    output (x, y, c) = strict_float (blurred (
        2 * (x - input.dim (0).min ()), 2 * (y - input.dim (1).min ()), c));
    _schedule (get_target (), input, output, x, y, c);
  }
};

static Func
_expand (const Image &coarse, const Image &fine)
{
  Var x, y, c;
  const Expr x0 = fine.dim (0).min (), y0 = fine.dim (1).min ();
  const Expr i = x - x0, j = y - y0;
  Func sparse;
  sparse (x, y, c) = select (((i | j) & 1) == 0,
                             4.f * coarse (x0 + i / 2, y0 + j / 2, c), 0.f);
  Func expanded;
  expanded (x, y, c) = _blur (sparse, fine) (i, j, c);
  return expanded;
}

class Features : public Generator<Features>
{
public:
  Image input{ "input" }, coarse{ "coarse" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func expanded = _expand (coarse, input);
    const Expr low = min (input (x, y, 0), input (x, y, 1), input (x, y, 2));
    const Expr high = max (input (x, y, 0), input (x, y, 1), input (x, y, 2));
    const Expr saturation = .1f + .1f * (high - low) / max (1e-4f, high);
    const Expr distance = max (abs (low - .54f), abs (high - .54f));
    const Expr exposure = .2f + dt::approx_exp (-4.f * distance * distance);
    Expr energy = 0.f;
    for (int i = 0; i < 3; ++i)
      {
        const Expr detail = input (x, y, i) - expanded (x, y, i);
        energy += detail * detail;
      }
    const Expr weight = saturation * exposure * (.1f + sqrt (energy));
    output (x, y, c) = strict_float (select (c == 3, weight, input (x, y, c)));
    dt::interleaved_rgba (coarse);
    _schedule (get_target (), input, output, x, y, c);
  }
};

class Blend : public Generator<Blend>
{
public:
  Image input{ "input" }, coarse{ "coarse" }, previous{ "previous" };
  Input<int> base{ "base" }, first{ "first" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func expanded = _expand (coarse, input);
    const Expr band
        = input (x, y, c) - select (base != 0, 0.f, expanded (x, y, c));
    const Expr contribution = input (x, y, 3) * select (c == 3, 1.f, band);
    output (x, y, c) = strict_float (
        select (first != 0, 0.f, previous (x, y, c)) + contribution);
    dt::interleaved_rgba (coarse);
    dt::interleaved_rgba (previous);
    _schedule (get_target (), input, output, x, y, c);
  }
};

class Reconstruct : public Generator<Reconstruct>
{
public:
  Image input{ "input" }, coarse{ "coarse" }, original{ "original" };
  Input<int> base{ "base" }, final_level{ "final_level" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func expanded = _expand (coarse, input);
    const Expr weight = input (x, y, 3);
    const Expr band = input (x, y, c) / select (weight > 1e-8f, weight, 1.f);
    const Expr value = band + select (base != 0, 0.f, expanded (x, y, c));
    output (x, y, c)
        = strict_float (select (c == 3, original (x, y, 3), final_level != 0,
                                max (dt::finite_curve (value), 0.f), value));
    dt::interleaved_rgba (coarse);
    dt::interleaved_rgba (original);
    _schedule (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (BaseCurve<Channels>, dt_basecurve_channels)
HALIDE_REGISTER_GENERATOR (BaseCurve<dt::RGBNorm>, dt_basecurve_norm)
HALIDE_REGISTER_GENERATOR (Reduce, dt_basecurve_reduce)
HALIDE_REGISTER_GENERATOR (Features, dt_basecurve_features)
HALIDE_REGISTER_GENERATOR (Blend, dt_basecurve_blend)
HALIDE_REGISTER_GENERATOR (Reconstruct, dt_basecurve_reconstruct)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
