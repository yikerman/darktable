/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bspline.h"
#include "color.h"
#include "denoise.h"
#include "pointwise.h"
#include "reduction.h"

namespace
{
using namespace Halide;

struct Transform
{
  GeneratorInput<float[3]> white{ "white" }, power{ "power" }, gain{ "gain" };
  GeneratorInput<float> offset{ "offset" };
  GeneratorInput<float[9]> matrix{ "matrix" };
};

void
_schedule_transform (const Target &target,
                     GeneratorInput<Buffer<float, 3>> &input,
                     GeneratorOutput<Buffer<float, 3>> &output, Var x, Var y,
                     Var c)
{
  if (target.has_gpu_feature ())
    return dt::schedule_rgba (target, input, output, x, y, c);
  // the inverse exponent magnifies different rounding in scalar tails.
  // vectorizing channels keeps every window on the same path
  dt::interleaved_rgba (input);
  dt::interleaved_rgba (output);
  output.bound (c, 0, 4).reorder (c, x, y).vectorize (c).parallel (y);
}

class Vst : public Generator<Vst>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Transform t;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::RGB signal;
    for (int i = 0; i < 3; ++i)
      {
        const Expr sample = max (input (x, y, i) / t.white[i] + t.offset, 0.f);
        // at unit power a log/exp round trip can swamp the variance of a
        // bright patch
        signal[i]
            = t.gain[i]
              * select (t.power[i] == 1.f, sample, pow (sample, t.power[i]));
      }
    const dt::RGB v = dt::transform (t.matrix, signal);
    output (x, y, c) = mux (c, { v[0], v[1], v[2], input (x, y, 3) });
    _schedule_transform (get_target (), input, output, x, y, c);
  }
};

class Inverse : public Generator<Inverse>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Transform t;
  Input<float[3]> bias{ "bias" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::RGB v = dt::transform (
        t.matrix, { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    for (int i = 0; i < 3; ++i)
      {
        const Expr u = max (v[i], 0.f), u2 = u * u;
        const Expr z
            = (u + sqrt (max (u2 + bias[i], 0.f))) / (2.f * t.gain[i]);
        const Expr current
            = select (t.power[i] == 1.f, z, pow (z, 1.f / t.power[i]))
              - t.offset;
        v[i] = t.white[i] * current;
      }
    output (x, y, c) = mux (c, { v[0], v[1], v[2], input (x, y, 3) });
    _schedule_transform (get_target (), input, output, x, y, c);
  }
};

class Variance : public Generator<Variance>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr n = input.dim (0).extent () * input.dim (1).extent ();
    // subtract an anchor before computing the mean to retain small variations
    // in bright patches
    Func shifted, square;
    shifted (x, y, c)
        = input (x, y, c)
          - input (input.dim (0).min (), input.dim (1).min (), c);
    const Func total = dt::sum_channels (get_target (), input, shifted, 3);
    const Expr delta = shifted (x, y, c) - total (c) / n;
    square (x, y, c) = delta * delta;
    const Func energy = dt::sum_channels (get_target (), input, square, 3);
    output (c) = energy (c) / max (1, n - 1);

    dt::interleaved_rgba (input);
    output.dim (0).set_bounds (0, 3);
    output.bound (c, 0, 3).unroll (c);
    if (get_target ().has_gpu_feature ())
      output.gpu_single_thread ();
  }
};

class Wavelet : public Generator<Wavelet>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> step{ "step" };
  Input<float> variance{ "variance" };
  Output<Buffer<float, 3>> coarse{ "coarse" };

  void
  generate ()
  {
    Var x, y, c;
    const Func src = BoundaryConditions::repeat_edge (input);
    // the color-distance weight couples the two axes of the five-tap spline
    dt::RGB sum = { 0.f, 0.f, 0.f };
    Expr norm = 0.f;
    for (int j = -2; j <= 2; ++j)
      for (int i = -2; i <= 2; ++i)
        {
          dt::RGB sample;
          Expr distance = 0.f;
          for (int k = 0; k < 3; ++k)
            {
              sample[k] = src (x + i * step, y + j * step, k);
              const Expr delta = sample[k] - input (x, y, k);
              distance += delta * delta;
            }
          const float spatial
              = dt::binomial5_taps[i + 2] * dt::binomial5_taps[j + 2];
          const Expr w = spatial
                         * dt::denoise_weight (
                             max (0.f, distance * (.02f / variance) - 9.f));
          for (int k = 0; k < 3; ++k)
            sum[k] += w * sample[k];
          norm += w;
        }
    coarse (x, y, c) = mux (
        c, { sum[0] / norm, sum[1] / norm, sum[2] / norm, input (x, y, 3) });
    dt::schedule_weighted_wavelet (get_target (), input, coarse, x, y, c);
  }
};

class Threshold : public Generator<Threshold>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, coarse{ "coarse" };
  Input<float> variance{ "variance" };
  Input<float[3]> force{ "force" };
  Output<Buffer<float, 1>> threshold{ "threshold" };

  void
  generate ()
  {
    Var x, y, c;
    Func detail, square;
    detail (x, y, c) = input (x, y, c) - coarse (x, y, c);
    square (x, y, c) = detail (x, y, c) * detail (x, y, c);
    const Func energy = dt::sum_channels (get_target (), input, square, 3);
    const Expr n = input.dim (0).extent () * input.dim (1).extent ();
    const Expr sigma = sqrt (max (1e-6f, energy (c) / (n - 1) - variance));
    threshold (c)
        = mux (c, { force[0], force[1], force[2] }) * variance / sigma;
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (coarse);
    threshold.dim (0).set_bounds (0, 3);
    threshold.bound (c, 0, 3).unroll (c);
    if (get_target ().has_gpu_feature ())
      threshold.gpu_single_thread ();
  }
};

class Shrink : public Generator<Shrink>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, coarse{ "coarse" },
      accumulated{ "accumulated" };
  Input<Buffer<float, 1>> threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr limit
        = mux (c, { threshold (0), threshold (1), threshold (2), 0.f });
    const Expr detail = input (x, y, c) - coarse (x, y, c);
    // original = coarsest + sum(details), so subtract only what soft
    // thresholding removes
    output (x, y, c) = accumulated (x, y, c) - clamp (detail, -limit, limit);
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (coarse);
    dt::schedule_rgba (get_target (), accumulated, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Vst, dt_denoiseprofile_vst)
HALIDE_REGISTER_GENERATOR (Inverse, dt_denoiseprofile_inverse)
HALIDE_REGISTER_GENERATOR (Wavelet, dt_denoiseprofile_wavelet)
HALIDE_REGISTER_GENERATOR (Threshold, dt_denoiseprofile_threshold)
HALIDE_REGISTER_GENERATOR (Shrink, dt_denoiseprofile_shrink)
HALIDE_REGISTER_GENERATOR (Variance, dt_denoiseprofile_variance)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
