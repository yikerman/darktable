/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
using s = toneequal_settings;
using enum toneequal_filter;

bool
s::guided () const
{
  return details == toneequal_filter::guided || details == averaged_guided;
}

bool
s::averaged () const
{
  return details == averaged_guided || details == averaged_eigf;
}

toneequal_grid::toneequal_grid (const s &p, int w, int h)
{
  const int r = int ((p.blending / 100 * std::max (w, h) - 1) / 2);
  const int step = p.guided () ? 4 : std::clamp (r, 1, 4);
  width = std::max (1, w / step);
  height = std::max (1, h / step);
  radius = std::max (float (r) / step, 1.f);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  operation_memory m{ .fixed_bytes = toneequal_samples * sizeof (float),
                      .managed_bytes_per_pixel = sizeof (float) };
  if (p.details != none)
    {
      const toneequal_grid g (p, frame.bounds.width, frame.bounds.height);
      const auto size = std::size_t (g.width) * g.height;
      // original and final guides, with two intermediate grids for iterated GF
      m.managed_bytes_per_pixel *= 2;
      if (p.guided () && p.iterations > 1)
        m.managed_bytes_per_pixel += sizeof (float);
      // each scan carries four values. the unquantized EIGF needs one
      // seed per direction and only two channels between passes
      const bool paired = !p.guided () && p.quantization == 0;
      const std::size_t longest = std::max (g.width, g.height);
      const auto scans = 2 * 4 * (size + (paired ? 1 : 2) * longest);
      m.fixed_bytes += sizeof (float) * (scans + 2 * (paired ? 2 : 4) * size);
    }
  return m;
}

static double
_basis (double ev, int index, double denominator)
{
  const double d = ev - (index - 7) * (8. / 7);
  return std::exp (-d * d / denominator);
}

toneequal_curve::toneequal_curve (const s &p)
    : denominator (std::exp2 (2. + p.smoothing))
{
  // fit eight overlapping Gaussians to nine linear gains. Givens rotations
  // avoid squaring the condition number at high smoothing
  std::array<std::array<double, 9>, 9> a{};
  for (int i = 0; i < 9; ++i)
    {
      for (int j = 0; j < 8; ++j)
        a[i][j] = _basis (i - 8, j, denominator);
      a[i][8] = std::exp2 (double (p.bands[i]));
    }
  for (int j = 0; j < 8; ++j)
    for (int i = j + 1; i < 9; ++i)
      {
        const double norm = std::hypot (a[j][j], a[i][j]);
        const double c = a[j][j] / norm, sn = a[i][j] / norm;
        for (int k = j; k < 9; ++k)
          {
            const double u = a[j][k], v = a[i][k];
            a[j][k] = c * u + sn * v;
            a[i][k] = c * v - sn * u;
          }
      }
  for (int j = 7; j >= 0; --j)
    {
      double v = a[j][8];
      for (int k = j + 1; k < 8; ++k)
        v -= a[j][k] * factors[k];
      factors[j] = v / a[j][j];
    }
}

double
toneequal_curve::operator() (double ev) const
{
  double gain = 0;
  for (int i = 0; i < 8; ++i)
    gain += factors[i] * _basis (ev, i, denominator);
  return gain;
}

s
toneequal_adjust (s p, float ev, float offset)
{
  const double width = std::exp2 (double (p.smoothing));
  for (int i = 0; i < 9; ++i)
    {
      const double d = (i - 8 - ev) / width;
      p.bands[i] += offset * std::exp (-.5 * d * d);
    }
  const toneequal_curve curve (p);
  for (int i = 0; i < 9; ++i)
    p.bands[i] = std::log2 (std::clamp (curve (i - 8), .25, 4.));
  return p;
}

s
toneequal_auto (s p, const toneequal_reading &r, bool contrast)
{
  // undo the mask compensation, then map the central 90% to [-7, -1] EV
  constexpr double center = 1. / 16;
  const double e = std::exp2 (p.exposure_boost),
               c = std::exp2 (p.contrast_boost);
  const auto undo
      = [=] (double v) { return ((std::exp2 (v) - center) / c + center) / e; };
  const double a = undo (r.low), b = undo (r.high);
  const double mix = a * (.5 - center) + b * (center - 1. / 128);
  if (mix <= 0)
    return p;
  if (!contrast)
    p.exposure_boost
        = std::clamp (std::log2 (center * (.5 - 1. / 128) / mix), -16., 16.);
  else if (b > a)
    {
      double delta = std::log2 (mix / (center * (b - a)) / c);
      if (delta > 0 && p.details == eigf)
        delta += (-.0276 + .01823 * p.feathering - .2434 * delta)
                 * std::clamp (2. - p.feathering / 5., 0., 1.);
      else if (delta > 0 && p.details == guided)
        delta = .0235 + 1.1225 * delta;
      p.contrast_boost = std::clamp (p.contrast_boost + delta, -16., 16.);
    }
  return p;
}

static auto
_presets ()
{
  std::vector<operation_definition<s>::preset> result;
  const auto add = [&] (const char *label, const s &p)
    { result.push_back ({ label, p }); };
  add (N_ ("simple tone curve"), { .method = toneequal_method::power,
                                   .details = none,
                                   .blending = .01f,
                                   .exposure_boost = -.5f });
  add (N_ ("mask blending | all purposes"), {});
  add (N_ ("mask blending | people with backlight"),
       { .iterations = 3, .blending = 1, .feathering = 10 });
  const auto compress = [&] (const char *first, const char *second, float t,
                             float diameter, float feather, int n)
    {
      const float u = 5.f / 3 * t;
      s p{ .bands = { t, u, u, t, 0, -t, -u, -u, -t },
           .iterations = n,
           .blending = diameter,
           .feathering = feather,
           .exposure_boost = -1.57f };
      add (first, p);
      p.details = guided;
      p.feathering = 500;
      add (second, p);
    };
  compress (N_ ("compress shadows/highlights | EIGF | strong"),
            N_ ("compress shadows/highlights | GF | strong"), .65f, 2, 20, 5);
  compress (N_ ("compress shadows/highlights | EIGF | medium"),
            N_ ("compress shadows/highlights | GF | medium"), .45f, 3, 7, 3);
  compress (N_ ("compress shadows/highlights | EIGF | soft"),
            N_ ("compress shadows/highlights | GF | soft"), .25f, 5, 1, 1);
  const auto expand = [&] (const char *name, float t)
    {
      s p{ .bands = { -15, -14, -12, -8, 0, 8, 12, 14, 15 },
           .details = none,
           .feathering = 500,
           .exposure_boost = -1.57f };
      for (float &b : p.bands)
        b = b / 9 * t;
      add (name, p);
    };
  expand (N_ ("contrast tone curve | soft"), .25f);
  expand (N_ ("contrast tone curve | medium"), .45f);
  expand (N_ ("contrast tone curve | strong"), .65f);
  add (N_ ("relight: fill-in"),
       { .bands = { 0, .15f, .6f, 1.15f, 1.33f, 1.15f, .6f, .15f, 0 },
         .exposure_boost = -.5f });
  return result;
}

static field<s>
_band (int i, const char *key, const char *label)
{
  return { .key = key,
           .value = [i] (auto &p) -> auto & { return p.bands[i]; },
           .label = label,
           .min = -2,
           .max = 2,
           .suffix = N_ (" EV") };
}

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  // the reduced grid is anchored to the frame. recursive filters require both
  // ends
  return p.details == none ? next (window) : frame.bounds;
}

static std::vector<field<s>>
_fields ()
{
  return {
    _band (0, "noise", N_ ("-8 EV")),
    _band (1, "ultra_deep_blacks", N_ ("-7 EV")),
    _band (2, "deep_blacks", N_ ("-6 EV")),
    _band (3, "blacks", N_ ("-5 EV")),
    _band (4, "shadows", N_ ("-4 EV")),
    _band (5, "midtones", N_ ("-3 EV")),
    _band (6, "highlights", N_ ("-2 EV")),
    _band (7, "whites", N_ ("-1 EV")),
    _band (8, "speculars", N_ ("+0 EV")),
    { .key = "smoothing",
      .value = &s::smoothing,
      .label = N_ ("curve smoothing"),
      .min = -2.33,
      .max = 1.67,
      .tooltip = N_ ("positive values will produce more progressive tone "
                     "transitions\nbut the curve might become oscillatory in "
                     "some settings.\nnegative values will avoid oscillations "
                     "and behave more robustly\nbut may produce brutal tone "
                     "transitions and damage local contrast."),
      .soft_min = -1,
      .soft_max = 1 },
    { .key = "method",
      .value = &s::method,
      .label = N_ ("luminance estimator"),
      .choices
      = { N_ ("RGB average"), N_ ("HSL lightness"), N_ ("HSV value / RGB max"),
          N_ ("RGB sum"), N_ ("RGB euclidean norm"), N_ ("RGB power norm"),
          N_ ("RGB geometric mean") },
      .tooltip
      = N_ ("preview the mask and chose the estimator that gives you the\n"
            "higher contrast between areas to dodge and areas to burn") },
    { .key = "details",
      .value = &s::details,
      .label = N_ ("preserve details"),
      .choices = { N_ ("no"), N_ ("averaged guided filter"),
                   N_ ("guided filter"), N_ ("averaged EIGF"), N_ ("EIGF") },
      .tooltip
      = N_ ("'no' affects global and local contrast (safe if you only add "
            "contrast)\n"
            "'guided filter' only affects global contrast and tries to "
            "preserve local contrast\n"
            "'averaged guided filter' is a geometric mean of 'no' and 'guided "
            "filter' methods\n"
            "'EIGF' (exposure-independent guided filter) is a guided filter "
            "that is"
            " exposure-independent, it smooths shadows and highlights the "
            "same way"
            " (contrary to guided filter which smooths less the highlights)\n"
            "'averaged EIGF' is a geometric mean of 'no' and "
            "'exposure-independent"
            " guided filter' methods") },
    { .key = "iterations",
      .value = &s::iterations,
      .label = N_ ("filter diffusion"),
      .min = 1,
      .max = 20,
      .step = 1,
      .digits = 0,
      .tooltip
      = N_ ("number of passes of guided filter to apply\n"
            "helps diffusing the edges of the filter at the expense of speed"),
      .soft_max = 5 },
    { .key = "blending",
      .value = &s::blending,
      .label = N_ ("smoothing diameter"),
      .min = .01,
      .max = 100,
      .tooltip
      = N_ ("diameter of the blur in percent of the largest image size\n"
            "warning: big values of this parameter can make the darkroom\n"
            "preview much slower if denoise profiled is used."),
      .soft_min = 1,
      .soft_max = 45,
      .suffix = "%" },
    { .key = "feathering",
      .value = &s::feathering,
      .label = N_ ("edges refinement/feathering"),
      .min = .01,
      .max = 10000,
      .tooltip
      = N_ ("precision of the feathering:\n"
            "higher values force the mask to follow edges more closely\n"
            "but may void the effect of the smoothing\n"
            "lower values give smoother gradients and better smoothing\n"
            "but may lead to inaccurate edges taping and halos"),
      .soft_min = .1,
      .soft_max = 50 },
    { .key = "quantization",
      .value = &s::quantization,
      .label = N_ ("mask quantization"),
      .max = 2,
      .tooltip = N_ (
          "0 disables the quantization.\n"
          "higher values posterize the luminance mask to help the guiding\n"
          "produce piece-wise smooth areas when using high feathering values"),
      .suffix = N_ (" EV") },
    { .key = "exposure_boost",
      .value = &s::exposure_boost,
      .label = N_ ("mask exposure compensation"),
      .min = -16,
      .max = 16,
      .tooltip
      = N_ ("use this to slide the mask average exposure along channels\n"
            "for a better control of the exposure correction with the "
            "available nodes."),
      .soft_min = -4,
      .soft_max = 4,
      .suffix = N_ (" EV") },
    { .key = "contrast_boost",
      .value = &s::contrast_boost,
      .label = N_ ("mask contrast compensation"),
      .min = -16,
      .max = 16,
      .tooltip
      = N_ ("use this to counter the averaging effect of the guided filter\n"
            "and dilate the mask contrast around -4EV\n"
            "this allows to spread the exposure histogram over more channels\n"
            "for a better control of the exposure correction."),
      .soft_min = -2,
      .soft_max = 2,
      .suffix = N_ (" EV") },
  };
}

extern const operation_spec toneequal_spec = operation_definition<s>{
  .label = N_ ("tone equalizer"),
  .model = color_model::rgb,
  .fields = _fields (),
  .needs = _needs,
  .memory = _memory,
  .order = 24,
  .reading = reading_domain::complete_input,
  .presets = _presets (),
  .view = parameters<toneequal_view> (
      { { .key = "mask",
          .value = &toneequal_view::mask,
          .label = N_ ("display exposure mask") } })
};
}
