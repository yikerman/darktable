/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/curve.h"
#include <cmath>

namespace dt::ops
{
namespace
{
using s = tonecurve_settings;
using definition = operation_definition<s>;

std::vector<definition::preset>
_presets ()
{
  s p;
  p.methods.fill (interpolation::cubic_spline);
  p.preserve_colors = 0;
  p.curves[1] = p.curves[2]
      = { { 0, 0 },   { .08, .08 }, { .3, .3 }, { .5, .5 },
          { .7, .7 }, { .92, .92 }, { 1, 1 } };
  auto &lightness = p.curves[0];
  lightness = { { 0, 0 },
                { .003862, .007782 },
                { .076613, .156182 },
                { .169355, .290352 },
                { .774194, .773852 },
                { 1, 1 } };
  std::vector<definition::preset> presets{ { N_ ("contrast compression"),
                                             p } };
  const std::array x{ 0., .08, .17, .5, .83, .92, 1. };
  const auto contrast = [&] (const char *name, double amount, double gamma)
    {
      constexpr std::array delta{ 0., -.02, -.03, 0., .03, .02, 0. };
      lightness.clear ();
      for (std::size_t i = 0; i < x.size (); ++i)
        lightness.push_back ({ std::pow (x[i], gamma),
                               std::pow (x[i] + amount * delta[i], gamma) });
      presets.push_back ({ name, p });
    };
  contrast (N_ ("gamma 1.0 (linear)"), 0, 1);
  contrast (N_ ("contrast - med (linear)"), 1, 1);
  contrast (N_ ("contrast - high (linear)"), 2, 1);
  contrast (N_ ("contrast - med (gamma 2.2)"), 1, 2.2);
  contrast (N_ ("contrast - high (gamma 2.2)"), 2, 2.2);

  p.methods[0] = interpolation::monotone_hermite;
  const auto power = [&] (const char *name, auto evaluate)
    {
      lightness.clear ();
      for (const double t : x)
        lightness.push_back ({ t, evaluate (t) });
      presets.push_back ({ name, p });
    };
  power (N_ ("gamma 2.0"), [] (double t) { return t * t; });
  power (N_ ("gamma 0.5"), [] (double t) { return std::sqrt (t); });
  power (N_ ("logarithm (base 2)"),
         [] (double t) { return std::log2 (1 + t); });
  power (N_ ("exponential (base 2)"),
         [] (double t) { return std::exp2 (t) - 1; });
  return presets;
}
}

extern const operation_spec tonecurve_spec = definition{
  .label = N_ ("tone curve"),
  .model = color_model::lab,
  .fields
  = { { .key = "space",
        .value = &s::space,
        .label = N_ ("color space"),
        .choices
        = { N_ ("Lab, linked channels"), N_ ("Lab, independent channels"),
            N_ ("XYZ, linked channels"), N_ ("RGB, linked channels") },
        .tooltip
        = N_ ("if set to auto, a and b curves have no effect and are not "
              "displayed. chroma values (a and b) of each pixel are then "
              "adjusted based on L curve data. auto XYZ is similar but "
              "applies the saturation changes in XYZ space.") },
      { .key = "interpolation",
        .value = [] (auto &p) -> auto & { return p.methods[0]; },
        .label = N_ ("interpolation method"),
        .choices = interpolation_choices (),
        .tooltip = N_ ("change this method if you see oscillations or cusps "
                       "in the curve\n"
                       "- cubic spline is better to produce smooth curves but "
                       "oscillates when nodes are too close\n"
                       "- centripetal is better to avoids cusps and "
                       "oscillations with close nodes but is less smooth\n"
                       "- monotonic is better for accuracy of pure analytical "
                       "functions (log, gamma, exp)"),
        .hidden = true },
      { .key = "a_interpolation",
        .value = [] (auto &p) -> auto & { return p.methods[1]; },
        .label = N_ ("a"),
        .choices = interpolation_choices (),
        .hidden = true },
      { .key = "b_interpolation",
        .value = [] (auto &p) -> auto & { return p.methods[2]; },
        .label = N_ ("b"),
        .choices = interpolation_choices (),
        .hidden = true },
      { .key = "preserve_colors",
        .value = &s::preserve_colors,
        .label = N_ ("preserve colors"),
        .choices = preserve_color_choices (),
        .tooltip = N_ ("method to preserve colors when applying contrast") },
      { .key = "unbound_ab",
        .value = &s::unbound_ab,
        .label = N_ ("extrapolate chroma"),
        .hidden = true },
      { .key = "L",
        .value
        = curve_member<s> ([] (auto &p) -> auto & { return p.curves[0]; }),
        .label = N_ ("L"),
        .hidden = true },
      { .key = "a",
        .value
        = curve_member<s> ([] (auto &p) -> auto & { return p.curves[1]; }),
        .label = N_ ("a"),
        .hidden = true },
      { .key = "b",
        .value
        = curve_member<s> ([] (auto &p) -> auto & { return p.curves[2]; }),
        .label = N_ ("b"),
        .hidden = true } },
  .memory =
      [] (const s &p, const operation_frame &)
    {
      const std::size_t tables = p.space == tone_space::independent ? 3
                                 : p.space == tone_space::lab       ? 1
                                                                    : 2;
      return operation_memory{ .fixed_bytes
                               = tables * 65536 * sizeof (float) };
    },
  .order = 48,
  .presets = _presets ()
};
}
