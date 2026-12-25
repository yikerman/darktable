/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "gaussian.h"
#include "model_grid.h"
#include "pointwise.h"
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

Expr
_quantize (Expr value, Expr step)
{
  const Expr spacing = select (step == 0.f, 1.f, std::log (2.f) * step);
  const Expr quantized = exp (floor (log (value) / spacing) * spacing);
  return select (step == 0.f, value, clamp (quantized, 0x1p-14f, 4.f));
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
    Func moments, model;
    moments (x, y, c) = mux (c, { g, s, g * g, g * s });
    dt::schedule_channels (device_target, moments, x, y, c, 4);
    const Func mean
        = dt::box_mean (device_target, grid, moments, radius, 4, 1);
    const Expr G = mean (x, y, 0), S = mean (x, y, 1);
    const Expr variance = mean (x, y, 2) - G * G,
               covariance = mean (x, y, 3) - G * S;
    const Expr a = covariance / max (variance + feathering, 1e-15f);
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
    constexpr int channels = Quantized ? 4 : 2;
    const Expr value = input (x, y, 0);
    Func guide, moments, statistics;
    // EIGF quantizes the full image before reducing the guide
    guide (x, y, c) = _quantize (value, quantization);
    const Func signal = dt::resize_grid (input, input, grid);
    const Expr s = signal (x, y, 0);
    const Expr g
        = Quantized ? dt::resize_grid (guide, input, grid) (x, y, 0) : s;
    moments (x, y, c) = mux (c, { g, g * g, s, s * g });
    dt::schedule_channels (device_target, moments, x, y, c, channels);
    const Func mean = gaussian.blur (device_target, grid, moments, channels);
    const Expr G = mean (x, y, 0), S = mean (x, y, channels - 2);
    // form the variance on the reduced grid before interpolating it
    statistics (x, y, c) = mux (c, { G, mean (x, y, 1) - G * G, S,
                                     mean (x, y, channels - 1) - G * S });
    dt::schedule_channels (device_target, statistics, x, y, c, channels);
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
    const Expr a = covariance / (variance + feathering);
    output (x, y, c)
        = _blend (value, a, full (x, y, channels - 2) - a * avg, average);

    output.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (device_target, output, x, y, c, 1);
  }
};

class ToneEqual : public Generator<ToneEqual>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, mask{ "mask" };
  Input<float[8]> factors{ "factors" };
  Input<float> denominator{ "denominator" };
  Input<int> display{ "display" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr level = mask (x, y, 0);
    const Expr exposure = clamp (log (level) / std::log (2.f), -8.f, 0.f);
    Expr gain = 0.f;
    for (int i = 0; i < 8; ++i)
      {
        const Expr distance = exposure - (i - 7) * 8.f / 7.f;
        gain += exp (-distance * distance / denominator) * factors[i];
      }
    const Expr intensity
        = sqrt (clamp ((level - 1.f / 256.f) * (256.f / 255.f), 0.f, 1.f));
    const Expr pixel = input (x, y, c);
    output (x, y, c) = select (display != 0, select (c == 3, pixel, intensity),
                               pixel * clamp (gain, .25f, 4.f));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Luminance, dt_toneequal_mask)
HALIDE_REGISTER_GENERATOR (Guided, dt_toneequal_guided)
HALIDE_REGISTER_GENERATOR (Eigf<false>, dt_toneequal_eigf)
HALIDE_REGISTER_GENERATOR (Eigf<true>, dt_toneequal_eigf_quantized)
HALIDE_REGISTER_GENERATOR (ToneEqual, dt_toneequal)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
