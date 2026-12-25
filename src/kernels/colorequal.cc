/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "gamut.h"
#include "gaussian.h"
#include "model_grid.h"
#include "pointwise.h"
#include "scharr_gradient.h"
#include "ucs.h"

namespace
{
using namespace Halide;
using dt::RGB;

struct Weights
{
  GeneratorInput<Buffer<float, 1>> weights{ "weights" };
  GeneratorInput<float> threshold{ "threshold" };

  Expr
  operator() (Expr saturation) const
  {
    const Expr half = (weights.dim (0).extent () - 1) / 2;
    return dt::sample_lut (weights,
                           min ((1.f + saturation) * half, 2 * half - 1));
  }
};

// both passes fit two local affine functions of chromaticity. The first
// models UV itself and the second models saturation and brightness
struct ChromaGuide
{
  dt::ModelGrid grid;
  GeneratorInput<float> feathering{ "feathering" };
  dt::Gaussian gaussian;

  struct Fit
  {
    Expr u, v;
    Expr first, second;
    Expr hue;
  };

  template <typename Image>
  Fit
  fit (const Target &device_target, const Image &image, Var x, Var y, Func luv,
       Func changes = Func (), dt::Gaussian *brightness = nullptr)
  {
    Var c;
    const bool prefilter = !brightness;
    const auto average = [&] (Func values, int channels)
      {
        const Func mean
            = gaussian.blur (device_target, grid, values, channels);
        dt::Gaussian::store_sum (device_target, mean, channels);
        return mean;
      };

    Func values, pairs;
    const Func guide = dt::resize_grid (luv, image, grid);
    const Expr u = guide (x, y, 1), v = guide (x, y, 2);
    Func signal;
    if (prefilter)
      values (x, y, c) = select (c == 0, u, v);
    else
      {
        signal = dt::resize_grid (changes, image, grid);
        values (x, y, c)
            = mux (c, { u, v, signal (x, y, 0), signal (x, y, 1) });
      }
    dt::schedule_channels (device_target, values, x, y, c, prefilter ? 2 : 4);
    const Expr U = values (x, y, 0), V = values (x, y, 1);
    pairs (x, y, c) = mux (c, { U * U, U * V, V * V });
    const Func mean = average (values, prefilter ? 2 : 4);
    const Func second = average (pairs, 3);
    const Expr mu = mean (x, y, 0), mv = mean (x, y, 1);
    const Expr uu = second (x, y, 0) - mu * mu;
    const Expr uv = second (x, y, 1) - mu * mv;
    const Expr vv = second (x, y, 2) - mv * mv;

    Expr first = mu, last = mv;
    std::array<Expr, 4> cov = { uu, uv, uv, vv };
    if (!prefilter)
      {
        Func b, products;
        b (x, y, c) = signal (x, y, 2);
        dt::schedule_channels (device_target, b, x, y, c, 1);
        const Expr s = values (x, y, 3), t = b (x, y, 0);
        products (x, y, c) = mux (c, { U * s, V * s, U * t, V * t });
        const Func cross = average (products, 4);
        first = mean (x, y, 3);
        // only the brightness mean has a narrower window than the guide
        last = brightness->blur (device_target, grid, b, 1) (x, y, 0);
        cov = { cross (x, y, 0) - mu * first, cross (x, y, 1) - mv * first,
                cross (x, y, 2) - mu * last, cross (x, y, 3) - mv * last };
      }

    const Expr a = uu + feathering, d = vv + feathering;
    const Expr det = a * d - uv * uv;
    const Expr stable = abs (det) > 4.f * FLT_EPSILON;
    Expr slope[4];
    for (int i : { 0, 2 })
      {
        slope[i] = select (stable,
                           cov[i] * (d / det) - cov[i + 1] * (uv / det), 0.f);
        slope[i + 1] = select (
            stable, cov[i + 1] * (a / det) - cov[i] * (uv / det), 0.f);
      }
    Func model;
    model (x, y, c) = mux (
        c, { slope[0], slope[1], first - slope[0] * mu - slope[1] * mv,
             slope[2], slope[3], last - slope[2] * mu - slope[3] * mv });
    dt::schedule_channels (device_target, model, x, y, c, 6);
    const Func coefficients
        = dt::resize_grid (average (model, 6), grid, image);

    // at native resolution the means replace the guide and hue offset
    // before applying the model. A reduced grid preserves the originals
    const Expr native = image.dim (0).extent () == grid.width
                        && image.dim (1).extent () == grid.height;
    const Expr i = min (x - image.dim (0).min (), grid.width - 1);
    const Expr j = min (y - image.dim (1).min (), grid.height - 1);
    const Expr gu = select (native, mean (i, j, 0), luv (x, y, 1));
    const Expr gv = select (native, mean (i, j, 1), luv (x, y, 2));
    const auto fitted = [&] (int k)
      {
        return coefficients (x, y, k) * gu + coefficients (x, y, k + 1) * gv
               + coefficients (x, y, k + 2);
      };
    Expr hue;
    if (!prefilter)
      hue = select (native, mean (i, j, 2), changes (x, y, 0));
    return { gu, gv, fitted (0), fitted (3), hue };
  }
};

template <bool Filtered> class Prepare : public Generator<Prepare<Filtered>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[9]> from_pipe{ "from_pipe" };
  Weights weight;
  dt::Gaussian saturation{ "saturation" };
  ChromaGuide guide;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    const RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const RGB luv = dt::xyz_to_ucs_luv (dt::transform (from_pipe, rgb));
    const Expr high = max (rgb[0], rgb[1], rgb[2]);
    const Expr delta = high - min (rgb[0], rgb[1], rgb[2]);
    Func raw;
    raw (x, y, c) = select (high > 0x1p-16f && delta > 0x1p-16f,
                            min (delta / high, 1e9f), 0.f);
    const Func sat = saturation.blur (device_target, input, raw, 1);
    Func source;
    source (x, y, c) = mux (c, { luv[0], luv[1], luv[2], sat (x, y, 0) });
    if constexpr (Filtered)
      {
        dt::schedule_channels (device_target, source, x, y, c, 4);
        const Expr w = weight (source (x, y, 3) - weight.threshold);
        const auto uv = guide.fit (device_target, input, x, y, source);
        output (x, y, c)
            = mux (c, { source (x, y, 0), lerp (uv.u, uv.first, w),
                        lerp (uv.v, uv.second, w), source (x, y, 3) });
      }
    else
      output (x, y, c) = source (x, y, c);
    dt::schedule_rgba (device_target, input, output, x, y, c);
  }
};

struct HSB
{
  GeneratorInput<Buffer<float, 3>> image{ "image" };
  GeneratorInput<float> white{ "white" };

  Func
  values (Var x, Var y, Var c)
  {
    dt::interleaved_rgba (image);
    const RGB luv = { image (x, y, 0), image (x, y, 1), image (x, y, 2) };
    const RGB jch = dt::ucs_luv_to_jch (luv, white);
    const Expr b = dt::ucs_brightness (jch[0], jch[1]);
    Func hsb;
    hsb (x, y, c)
        = mux (c, { jch[2], dt::ucs_saturation (jch[1], b), b, jch[1] });
    return hsb;
  }
};

class Readout : public Generator<Readout>
{
public:
  HSB source;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = source.values (x, y, c) (x, y, c);
    output.dim (0).set_stride (3);
    output.dim (2).set_bounds (0, 3).set_stride (1);
    dt::schedule_channels (get_target (), output, x, y, c, 3);
  }
};

template <bool Filtered>
class ColorEqual : public Generator<ColorEqual<Filtered>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  HSB source;
  GeneratorInput<Buffer<float, 1>[3]> curves{ "curves" };
  GeneratorInput<Buffer<float, 1>> gamut{ "gamut" };
  GeneratorInput<float[9]> to_pipe{ "to_pipe" };
  GeneratorInput<float> sat_effect{ "sat_effect" },
      bright_effect{ "bright_effect" };
  GeneratorInput<int> display{ "display" }, use_filter{ "use_filter" };
  Weights weight;
  GeneratorInput<float> bright_shift{ "bright_shift" },
      gradient_amp{ "gradient_amp" };
  ChromaGuide guide;
  dt::Gaussian brightness{ "brightness" }, scharr{ "scharr" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  RGB
  apply (Func hsb, Var x, Var y, const RGB &correction)
  {
    const Expr h = hsb (x, y, 0) + correction[0];
    const Expr s = max (0.f, hsb (x, y, 1) * (1.f + correction[1]));
    const Expr b = max (0.f, hsb (x, y, 2) * (1.f + correction[2]));
    const Expr j = dt::ucs_lightness (b, s * b);
    const Expr boundary = dt::ucs_chroma (
        j * source.white, dt::lookup_gamut (gamut, h), source.white);
    const Expr limit
        = dt::ucs_saturation (boundary, dt::ucs_brightness (j, boundary));
    const Expr chroma = b * dt::soft_clip (s, .8f * limit, limit);
    const RGB xyz = dt::ucs_to_xyz (
        { dt::ucs_lightness (b, chroma), chroma, h }, source.white);
    return dt::transform (to_pipe, xyz);
  }

  RGB
  visualize (Var x, Var y, Expr b, const RGB &correction, Expr gradient)
  {
    const Expr sat = source.image (x, y, 3);
    // the panel requests one plus the channel, adding four for a weight curve
    const Expr saturation = display == 2, brightness_mask = display == 3;
    const Expr show_curve = display == 6 || display == 7;
    const Expr threshold
        = select (display == 6, weight.threshold, bright_shift);
    const Expr v = sqrt (b * source.white);
    const Expr delta = select (
        saturation, correction[1], brightness_mask, correction[2], show_curve,
        weight (sat - threshold) - .5f, .2f * correction[0]);
    const Expr magnitude = select (abs (delta) < .002f, 0.f, abs (delta));
    const Expr low = max (0.f, v - magnitude);
    RGB rgb
        = { select (delta < 0.f, low, v), low, select (delta < 0.f, v, low) };

    // each column of the weight curve has sixteen subpixel samples
    const Expr width = output.dim (0).extent (),
               height = output.dim (1).extent ();
    const Expr epsilon = .5f / height;
    Var i;
    Func rows;
    const Expr w = weight ((i - 16 * output.dim (0).min ()) / (16.f * width)
                           - threshold);
    rows (i) = select (w > epsilon && w < 1.f - epsilon,
                       cast<int> ((1.f - w) * (height - 1)), -1);
    rows.compute_root ();
    if (this->get_target ().has_gpu_feature ())
      {
        Var ii;
        rows.gpu_tile (i, ii, 128, TailStrategy::GuardWithIf);
      }
    RDom r (0, 16);
    const Expr hit = maximum (select (
                         rows (16 * x + r) == y - output.dim (1).min (), 1, 0))
                     != 0;
    const Expr curve = show_curve && hit;
    for (int k = 0; k < 3; k++)
      rgb[k] = select (curve, k == 1 ? 1.f : 0.f,
                       brightness_mask && gradient > .1f,
                       k == 1 ? gradient : Expr (0.f), rgb[k]);
    return rgb;
  }

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    Func hsb = source.values (x, y, c);
    Func changes;
    const Expr h = hsb (x, y, 0), s = hsb (x, y, 1);
    const Expr chromatic = hsb (x, y, 3) > 0x1p-16f;
    changes (x, y, c) = mux (
        c, { select (chromatic, dt::lookup_gamut (curves[0], h), 0.f),
             select (chromatic, dt::lookup_gamut (curves[1], h), 1.f),
             select (chromatic, s * (dt::lookup_gamut (curves[2], h) - 1.f),
                     0.f) });
    const Func samples = BoundaryConditions::repeat_edge (source.image);
    Func saturation, gradient;
    saturation (x, y) = samples (x, y, 3);
    const Expr edge = max (
        0.f, dt::scharr_gradient (source.image, saturation, x, y) - .02f);
    gradient (x, y, c) = gradient_amp * (edge * edge);
    Expr strength
        = select (use_filter != 0, gradient (x, y, 0), source.image (x, y, 0));
    RGB correction;
    if constexpr (Filtered)
      {
        dt::schedule_channels (device_target, hsb, x, y, c, 4);
        dt::schedule_channels (device_target, changes, x, y, c, 3);
        dt::schedule_channels (device_target, gradient, x, y, c, 1);
        strength
            = scharr.blur (device_target, source.image, gradient, 1) (x, y, 0);
        const Expr sat = source.image (x, y, 3);
        const Expr sw = weight (sat - weight.threshold);
        const Expr bw
            = (1.f - clamp (strength, 0.f, 1.f)) * weight (sat - bright_shift);
        const auto model = guide.fit (device_target, source.image, x, y,
                                      source.image, changes, &brightness);
        correction = { model.hue, sat_effect * (model.first - 1.f) * sw,
                       bright_effect * model.second * bw };
      }
    else
      correction = { changes (x, y, 0), sat_effect * (changes (x, y, 1) - 1.f),
                     bright_effect * changes (x, y, 2) };

    const RGB rgb = apply (hsb, x, y, correction);
    const RGB visual = visualize (x, y, hsb (x, y, 2), correction, strength);
    const Expr result
        = select (display == 0, mux (c, { rgb[0], rgb[1], rgb[2] }),
                  mux (c, { visual[0], visual[1], visual[2] }));
    output (x, y, c) = select (c == 3, input (x, y, 3), result);
    dt::schedule_rgba (device_target, input, output, x, y, c);
    output.specialize (display == 0);
  }
};
}

HALIDE_REGISTER_GENERATOR (Prepare<false>, dt_colorequal_input)
HALIDE_REGISTER_GENERATOR (Prepare<true>, dt_colorequal_prefilter)
HALIDE_REGISTER_GENERATOR (Readout, dt_colorequal_hsb)
HALIDE_REGISTER_GENERATOR (ColorEqual<false>, dt_colorequal)
HALIDE_REGISTER_GENERATOR (ColorEqual<true>, dt_colorequal_guided)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
