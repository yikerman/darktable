/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "gaussian.h"
#include "model_grid.h"
#include "pointwise.h"
#include "reduction.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

class Luminance : public Generator<Luminance>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> method{ "method" };
  Input<float> exposure{ "exposure" }, fulcrum{ "fulcrum" },
      contrast{ "contrast" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const dt::RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const dt::RGB magnitude = { abs (rgb[0]), abs (rgb[1]), abs (rgb[2]) };
    // the signed mean, lightness and value precede the norms of the magnitudes
    const Expr level = select (
        method == 0, dt::rgb_norm (rgb, 3, 0.f), method == 1,
        dt::rgb_to_hsl (rgb)[2], method == 2, dt::rgb_norm (rgb, 2, 0.f),
        method == 6, pow (abs (rgb[0] * rgb[1] * rgb[2]), 1.f / 3.f),
        dt::rgb_norm (magnitude, method + 1, 0.f));
    output (x, y, c)
        = max ((level * exposure - fulcrum) * contrast + fulcrum, 0x1p-16f);

    dt::interleaved_rgba (input);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (get_target (), output, x, y, c, 1);
  }
};

constexpr float ceiling = 4.f;

Expr
_quantize (Expr value, Expr step)
{
  const Expr spacing = select (step == 0.f, 1.f, std::log (2.f) * step);
  const Expr quantized = exp (floor (log (value) / spacing) * spacing);
  return select (step == 0.f, value, clamp (quantized, 0x1p-14f, ceiling));
}

Expr
_blend (Expr value, Expr slope, Expr intercept, Expr average)
{
  const Expr filtered = max (value * slope + intercept, 0x1p-16f);
  return select (average != 0, sqrt (value * filtered), filtered);
}

class Guided : public Generator<Guided>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, base{ "base" };
  dt::ModelGrid grid;
  Input<int> radius{ "radius" };
  Input<float> feathering{ "feathering" }, quantization{ "quantization" };
  Input<int> average{ "average" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = get_target ();
    const Func signal = dt::resize_grid (input, input, grid);
    const Expr s = signal (x, y, 0), g = _quantize (s, quantization);
    // shifting one factor preserves variance and makes the moment zero
    // when the entire box clips to 4. even a tiny spurious slope
    // there is multiplied by the unbounded signal at every pass
    const Expr shift = select (quantization == 0.f, 0.f, ceiling);
    Func moments, model;
    moments (x, y, c) = mux (c, { g, s, g * (g - shift), g * s });
    dt::schedule_channels (device_target, moments, x, y, c, 4);
    const Func mean
        = dt::box_mean (device_target, grid, moments, radius, 4, 1);
    const Expr G = mean (x, y, 0), S = mean (x, y, 1);
    const Expr second = mean (x, y, 2), variance = second - G * (G - shift),
               covariance = mean (x, y, 3) - G * S;
    const Expr a = select (second == 0.f, 0.f,
                           covariance / max (variance + feathering, 1e-15f));
    model (x, y, c) = select (c == 0, a, S - a * G);
    dt::schedule_channels (device_target, model, x, y, c, 2);
    const Func smooth
        = dt::box_mean (device_target, grid, model, radius, 2, 1);
    const Func ab = dt::resize_grid (smooth, grid, output);
    const Func source = dt::resize_grid (base, base, output);
    output (x, y, c)
        = _blend (source (x, y, 0), ab (x, y, 0), ab (x, y, 1), average);

    output.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (device_target, output, x, y, c, 1);
  }
};

struct Distribution
{
  Expr mean, variance;
};

// the variance of a mixture includes the separation of its means.
// subtracting squared moments loses real variance in near-flat regions
Distribution
_mix (Distribution a, Distribution b, Expr t)
{
  const Expr delta = b.mean - a.mean;
  return { strict_float (a.mean + t * delta),
           strict_float ((1.f - t) * a.variance + t * b.variance
                         + t * (1.f - t) * delta * delta) };
}

Func
_statistics (const Target &target, Func source, Expr extent,
             const dt::Gaussian &gaussian)
{
  Var x, y, c;
  Func scan, result;
  RDom seed (-1, 1), r (0, extent);
  const Expr end = extent - 1;
  const auto sample = [&] (Expr row) -> Distribution
    { return { source (x, row, 0), source (x, row, 1) }; };
  const auto start = sample (select (c == 0, 0, end));
  scan (x, y, c) = Tuple (undef<float> (), undef<float> (), undef<float> (),
                          undef<float> ());
  scan (x, seed, c)
      = Tuple (start.mean, start.variance, start.mean, start.variance);

  // the Deriche impulse is k (1 + alpha |i|) q^|i|, q = exp(-alpha).
  // each normalized tail, starting one sample away, is a mixture of
  // the exponential average E and E applied twice. its first weight
  // is a2 / tail_mass, which determines the mixture before the last E
  const Expr k = gaussian.coefficients[0],
             d = 1.f + .5f * gaussian.coefficients[4];
  const Expr mix
      = 1.f - gaussian.coefficients[2] / (d * gaussian.coefficients[7]);
  const auto previous = scan (x, r - 1, c);
  const Distribution first{ previous[0], previous[1] },
      tail{ previous[2], previous[3] };
  const Expr row = max (r - 1, 0);
  const auto pixel = sample (select (c == 0, row, end - row));
  const auto next = _mix (first, pixel, d);
  const auto sum = _mix (tail, _mix (pixel, first, mix), d);
  scan (x, r, c) = Tuple (next.mean, next.variance, sum.mean, sum.variance);

  const auto a = scan (x, y, 0), b = scan (x, end - y, 1);
  const auto sides = _mix ({ a[2], a[3] }, { b[2], b[3] }, .5f);
  const auto full = _mix (sides, sample (y), k);
  result (y, x, c) = select (c == 0, full.mean, full.variance);
  scan.bound (c, 0, 2);
  dt::Gaussian::schedule_columns (target, result, { scan }, 2, seed, r);
  dt::Gaussian::store_sum (target, result, 2);
  return result;
}

template <bool Quantized> class Eigf : public Generator<Eigf<Quantized>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  dt::ModelGrid grid;
  GeneratorInput<float> feathering{ "feathering" },
      quantization{ "quantization" };
  GeneratorInput<int> average{ "average" };
  dt::Gaussian gaussian;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    const Expr value = input (x, y, 0);
    Func guide, moments, statistics;
    const Func signal = dt::resize_grid (input, input, grid);
    const Expr s = signal (x, y, 0);
    if constexpr (Quantized)
      {
        // EIGF quantizes the full image before reducing the guide
        guide (x, y, c) = _quantize (value, quantization);
        const Expr g = dt::resize_grid (guide, input, grid) (x, y, 0);
        moments (x, y, c) = mux (c, { g, g * g, s, s * g });
        dt::schedule_channels (device_target, moments, x, y, c, 4);
        const Func mean = gaussian.blur (device_target, grid, moments, 4);
        const Expr G = mean (x, y, 0), S = mean (x, y, 2);
        statistics (x, y, c) = mux (
            c, { G, mean (x, y, 1) - G * G, S, mean (x, y, 3) - G * S });
        dt::schedule_channels (device_target, statistics, x, y, c, 4);
      }
    else
      {
        moments (x, y, c) = select (c == 0, s, 0.f);
        dt::schedule_channels (device_target, moments, x, y, c, 2);
        const Func vertical
            = _statistics (device_target, moments, grid.height, gaussian);
        statistics
            = _statistics (device_target, vertical, grid.width, gaussian);
      }
    const Func full = dt::resize_grid (statistics, grid, output);
    const Expr avg = full (x, y, 0);
    const Expr norm = max (avg * value, 1e-6f);
    const Expr variance = full (x, y, 1) / norm;
    Expr covariance = variance;
    if constexpr (Quantized)
      {
        const Expr other = max (full (x, y, 2) * guide (x, y, 0), 1e-6f);
        covariance = full (x, y, 3) / sqrt (norm * other);
      }
    const Expr denominator = variance + feathering;
    const Expr a = covariance / denominator;
    // a can round to one in deep shadows while (1 - a) * avg
    // still contributes as much as the pixel at each pass
    const Expr b = Quantized ? full (x, y, 2) - a * avg
                             : (feathering / denominator) * avg;
    output (x, y, c) = _blend (value, a, b, average);

    output.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (device_target, output, x, y, c, 1);
  }
};

class Histogram : public Generator<Histogram>
{
public:
  Input<Buffer<float, 3>> mask{ "mask" };
  Output<Buffer<int32_t, 1>> bins{ "bins" };

  void
  generate ()
  {
    Var i;
    RDom r (mask.dim (0).min (), mask.dim (0).extent (), mask.dim (1).min (),
            mask.dim (1).extent ());
    const Expr ev = log (mask (r.x, r.y, 0)) / std::log (2.f);
    bins (i) = 0;
    bins (clamp (cast<int> ((ev + 10.f) * 32.f), 0, 511)) += 1;
    bins.dim (0).set_bounds (0, 512);
    dt::schedule_histogram_1d (get_target (), bins, i, r);
  }
};

class Spot : public Generator<Spot>
{
public:
  Input<Buffer<float, 3>> mask{ "mask" };
  Input<int> x{ "x" }, y{ "y" };
  Output<Buffer<float, 0>> level{ "level" };

  void
  generate ()
  {
    const Func sample = BoundaryConditions::repeat_edge (mask);
    Expr value = 0.f;
    for (int i = -1; i <= 1; ++i)
      for (int j = -1; j <= 1; ++j)
        {
          const float weight = i && j   ? .076555024f
                               : i || j ? .124401914f
                                        : .196172249f;
          value += sample (x + i, y + j, 0) * weight;
        }
    level () = value;
    if (get_target ().has_gpu_feature ())
      level.gpu_single_thread ();
  }
};

class ToneEqual : public Generator<ToneEqual>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, mask{ "mask" };
  Input<Buffer<float, 1>> curve{ "curve" };
  Input<int> display{ "display" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr level = mask (x, y, 0);
    const Expr exposure = clamp (log (level) / std::log (2.f), -8.f, 0.f);
    const Expr last = curve.dim (0).extent () - 1;
    const Expr coordinate = (exposure + 8.f) * (last / 8.f);
    const Expr i = clamp (cast<int> (coordinate), 0, last);
    const Expr gain
        = lerp (curve (i), curve (min (i + 1, last)), coordinate - i);
    const Expr intensity
        = sqrt (clamp ((level - 1.f / 256.f) * (256.f / 255.f), 0.f, 1.f));
    const Expr pixel = input (x, y, c);
    output (x, y, c) = select (c == 3, pixel, display != 0, intensity,
                               pixel * clamp (gain, .25f, 4.f));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Luminance, dt_toneequal_mask)
HALIDE_REGISTER_GENERATOR (Guided, dt_toneequal_guided)
HALIDE_REGISTER_GENERATOR (Eigf<false>, dt_toneequal_eigf)
HALIDE_REGISTER_GENERATOR (Eigf<true>, dt_toneequal_eigf_quantized)
HALIDE_REGISTER_GENERATOR (Histogram, dt_toneequal_histogram)
HALIDE_REGISTER_GENERATOR (Spot, dt_toneequal_spot)
HALIDE_REGISTER_GENERATOR (ToneEqual, dt_toneequal)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
