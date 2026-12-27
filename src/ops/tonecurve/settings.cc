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
  p.space = tone_space::lab;
  p.unbound_ab = false;
  p.methods.fill (interpolation::monotone_hermite);
  const auto camera
      = [&] (const char *name, preset_camera filter, curve_points points)
    {
      lightness = std::move (points);
      curve_points linear;
      for (std::size_t i = 0; i < lightness.size (); ++i)
        {
          const auto t
              = std::round (1e6 * double (i) / lightness.size ()) / 1e6;
          linear.push_back ({ t, t });
        }
      p.curves[1] = p.curves[2] = std::move (linear);
      presets.push_back ({ name, p, {}, { .camera = filter } });
    };
  camera (N_ ("Nikon D750"), { "NIKON CORPORATION", "NIKON D750" },
          { { 0.0, 0.0 },
            { 0.083508, 0.073677 },
            { 0.212191, 0.274799 },
            { 0.397095, 0.594035 },
            { 0.495025, 0.71466 },
            { 0.683565, 0.87855 },
            { 0.854059, 0.950927 },
            { 1.0, 1.0 } });
  camera (N_ ("NIKON D5100"), { "NIKON CORPORATION", "NIKON D5100" },
          { { 0.0, 0.0 },           { 0.000957, 0.000176 },
            { 0.002423, 0.000798 }, { 0.005893, 0.003685 },
            { 0.013219, 0.006619 }, { 0.023372, 0.011954 },
            { 0.03758, 0.017817 },  { 0.069695, 0.035353 },
            { 0.077276, 0.040315 }, { 0.123707, 0.082707 },
            { 0.145249, 0.112105 }, { 0.189168, 0.186135 },
            { 0.219576, 0.243677 }, { 0.290201, 0.385251 },
            { 0.42815, 0.613355 },  { 0.506199, 0.700256 },
            { 0.622833, 0.805488 }, { 0.702763, 0.870959 },
            { 0.935053, 0.990139 }, { 1.0, 1.0 } });
  camera (N_ ("Nikon D7000"), { "NIKON CORPORATION", "NIKON D7000" },
          { { 0.0, 0.0 },
            { 0.110633, 0.111192 },
            { 0.209771, 0.286963 },
            { 0.355888, 0.561236 },
            { 0.454987, 0.673098 },
            { 0.769212, 0.920485 },
            { 0.800468, 0.933428 },
            { 1.0, 1.0 } });
  camera (N_ ("Nikon D7200"), { "NIKON CORPORATION", "NIKON D7200" },
          { { 0.0, 0.0 },           { 0.000618, 0.003286 },
            { 0.001639, 0.003705 }, { 0.005227, 0.005101 },
            { 0.013299, 0.011192 }, { 0.016048, 0.01313 },
            { 0.037941, 0.027014 }, { 0.058195, 0.041339 },
            { 0.086531, 0.069088 }, { 0.116679, 0.107283 },
            { 0.155629, 0.159422 }, { 0.205477, 0.246265 },
            { 0.225923, 0.287343 }, { 0.348056, 0.509104 },
            { 0.360629, 0.534732 }, { 0.507562, 0.762089 },
            { 0.606899, 0.865692 }, { 0.734828, 0.947468 },
            { 0.895488, 0.992021 }, { 1.0, 1.0 } });
  camera (N_ ("NIKON D7500"), { "NIKON CORPORATION", "NIKON D7500" },
          { { 0.0, 0.0 },
            { 0.000421, 0.003412 },
            { 0.003775, 0.004001 },
            { 0.013762, 0.008704 },
            { 0.016698, 0.01023 },
            { 0.034965, 0.018732 },
            { 0.087311, 0.049808 },
            { 0.101389, 0.060789 },
            { 0.166845, 0.145269 },
            { 0.230944, 0.271288 },
            { 0.333399, 0.502609 },
            { 0.353207, 0.542549 },
            { 0.550014, 0.819535 },
            { 0.731749, 0.944033 },
            { 0.783283, 0.960546 },
            { 1.0, 1.0 } });
  camera (N_ ("Nikon D90"), { "NIKON CORPORATION", "NIKON D90" },
          { { 0.0, 0.0 },
            { 0.002915, 0.006453 },
            { 0.023324, 0.021601 },
            { 0.078717, 0.074963 },
            { 0.186589, 0.24223 },
            { 0.364432, 0.544956 },
            { 0.629738, 0.814127 },
            { 1.0, 1.0 } });
  camera (N_ ("Olympus OM-D E-M10 II"),
          { "OLYMPUS CORPORATION    ", "E-M10MarkII     " },
          { { 0.0, 0.0 },
            { 0.004036, 0.000809 },
            { 0.015047, 0.009425 },
            { 0.051948, 0.042053 },
            { 0.071777, 0.066635 },
            { 0.090018, 0.086722 },
            { 0.110197, 0.118773 },
            { 0.145817, 0.171861 },
            { 0.207476, 0.278652 },
            { 0.266832, 0.402823 },
            { 0.428061, 0.696319 },
            { 0.559728, 0.847113 },
            { 0.943576, 0.993482 },
            { 1.0, 1.0 } });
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
  .reading = reading_domain::complete_input,
  .presets = _presets ()
};
}
