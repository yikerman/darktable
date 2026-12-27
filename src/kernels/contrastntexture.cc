/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "model_grid.h"
#include "pointwise.h"
#include "rgb_norms.h"

#include <limits>

namespace
{
using namespace Halide;

constexpr float norm_min = 0x1p-16f;

// each level carries the lowpass and accumulated correction, both in EV
Expr
_ev (Expr linear)
{
  return log (max (linear, norm_min)) / std::log (2.f);
}

class Luminance : public Generator<Luminance>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> noise{ "noise" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const dt::RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const Expr rms = dt::rgb_norm (rgb, 5, 0.f) / std::sqrt (3.f);
    output (x, y, c) = select (c == 0, _ev (rms + noise), 0.f);
    dt::interleaved_rgba (input);
    dt::schedule_channels (get_target (), output, x, y, c, 2);
  }
};

class Level : public Generator<Level>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Gaussian gaussian;
  Input<float> pivot{ "pivot" }, feathering{ "feathering" }, gain{ "gain" };
  Input<float> noise_power{ "noise_power" }, bias_diff{ "bias_diff" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = get_target ();

    // centering limits cancellation when the variance is small
    const Expr value = input (x, y, 0), centered = value - pivot;
    Func moments;
    moments (x, y, c) = select (c == 0, centered, centered * centered);

    // clamp the recursive filter to each moment's input range between axes
    RDom rx (input.dim (0).min (), input.dim (0).extent ());
    RDom ry (input.dim (1).min (), input.dim (1).extent ());
    Func column, range;
    const Expr v = moments (x, ry, 0);
    column (x) = Tuple (minimum (v), maximum (v));
    range () = Tuple (minimum (column (rx)[0]), maximum (column (rx)[1]));
    column.compute_root ();
    range.compute_root ();
    if (device_target.has_gpu_feature ())
      {
        Var xi;
        column.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        range.gpu_single_thread ();
      }
    else
      column.parallel (x);

    const Expr low = range ()[0], high = range ()[1];
    const auto limit = [&] (Expr sample, Expr channel)
      {
        return select (channel == 0, clamp (sample, low, high),
                       clamp (sample, 0.f, max (low * low, high * high)));
      };
    const Func mean = gaussian.blur (device_target, input, moments, 2, limit);
    const Expr average = mean (x, y, 0);
    const Expr variance = max (mean (x, y, 1) - average * average, 0.f);
    const Expr a = variance / (variance + feathering);
    const Expr smooth = a * value + (1.f - a) * (average + pivot);
    const Expr linear = exp (smooth * std::log (2.f));
    const Expr power = linear * linear;
    const Expr wiener = max (power - noise_power, 0.f) / max (power, norm_min);
    const Expr detail = wiener * clamp (value - smooth, -5.f, 5.f);
    const Expr next
        = select (bias_diff == 0.f, smooth, _ev (linear - bias_diff));
    output (x, y, c) = select (c == 0, next, input (x, y, 1) + gain * detail);
    dt::schedule_channels (device_target, output, x, y, c, 2);
  }
};

class ContrastTexture : public Generator<ContrastTexture>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, base{ "base" };
  Input<float> pivot{ "pivot" }, width{ "width" }, curvature{ "curvature" };
  Input<float> shadows{ "shadows" }, highlights{ "highlights" };
  Input<int> display{ "display" }, lowpass{ "lowpass" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr ev = base (x, y, 0) - pivot, detail = base (x, y, 1);
    const Expr shifted = ev + width;
    const Expr tone
        = select (ev <= -width, shadows * ev, ev >= width, highlights * ev,
                  shadows * ev + curvature * shifted * shifted);
    const Expr pixel = input (x, y, c);
    // a highlight slope of 32 can overflow even on ordinary scene values.
    // limit all three channels by the same factor to preserve their ratios
    const Expr peak = max (max (abs (input (x, y, 0)), abs (input (x, y, 1))),
                           max (abs (input (x, y, 2)), 1.f));
    constexpr float largest = std::numeric_limits<float>::max ();
    const Expr gain = exp ((detail + (tone - ev)) * std::log (2.f));
    const Expr adjusted
        = select (gain >= strict_float (largest / peak),
                  strict_float ((pixel / peak) * largest), pixel * gain);

    const Expr gray = .5f + .5f * detail / sqrt (detail * detail + 1.f);
    const Expr intensity = 1.f / (1.f + exp (-ev * std::log (2.f)));
    const Expr tint = 2.f * intensity - 1.f;
    const Expr colored
        = intensity
          * select ((intensity < .5f) == (c == 2), 1.f, 1.f - tint * tint);
    const Expr mask = select (lowpass != 0, colored, gray);
    output (x, y, c) = select (display != 0, select (c == 3, 1.f, mask),
                               select (c == 3, pixel, adjusted));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Luminance, dt_contrastntexture_luminance)
HALIDE_REGISTER_GENERATOR (Level, dt_contrastntexture_level)
HALIDE_REGISTER_GENERATOR (ContrastTexture, dt_contrastntexture)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
