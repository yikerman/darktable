/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/curve.h"
#include <ranges>

namespace dt::ops
{
namespace
{
using s = basecurve_settings;
struct preset
{
  const char *label, *maker, *model;
  s settings;
};

const std::vector<preset> manufacturers{
  { N_ ("cubic spline"),
    "",
    "",
    { .points = { { 0.0, 0.0 }, { 1.0, 1.0 } },
      .method = interpolation::cubic_spline } },
  { N_ ("neutral"), "", "", {} },
  { N_ ("canon eos like"),
    "Canon",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.028226, 0.029677 },
                  { 0.120968, 0.232258 },
                  { 0.459677, 0.747581 },
                  { 0.858871, 0.967742 },
                  { 1.0, 1.0 } } } },
  { N_ ("canon eos like alternate"),
    "Canon",
    "EOS 5D Mark%",
    { .points = { { 0.0, 0.0 },
                  { 0.02621, 0.029677 },
                  { 0.108871, 0.232258 },
                  { 0.350806, 0.747581 },
                  { 0.669355, 0.967742 },
                  { 1.0, 1.0 } } } },
  { N_ ("nikon like"),
    "NIKON",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.03629, 0.036532 },
                  { 0.120968, 0.228226 },
                  { 0.459677, 0.759678 },
                  { 0.858871, 0.983468 },
                  { 1.0, 1.0 } } } },
  { N_ ("nikon like alternate"),
    "NIKON",
    "%D____%",
    { .points = { { 0.0, 0.0 },
                  { 0.012097, 0.007322 },
                  { 0.072581, 0.130742 },
                  { 0.310484, 0.729291 },
                  { 0.611321, 0.951613 },
                  { 1.0, 1.0 } } } },
  { N_ ("sony alpha like"),
    "SONY",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.031949, 0.036532 },
                  { 0.105431, 0.228226 },
                  { 0.434505, 0.759678 },
                  { 0.855738, 0.983468 },
                  { 1.0, 1.0 } } } },
  { N_ ("pentax like"),
    "PENTAX",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.032258, 0.024596 },
                  { 0.120968, 0.166419 },
                  { 0.205645, 0.328527 },
                  { 0.604839, 0.790171 },
                  { 1.0, 1.0 } } } },
  { N_ ("ricoh like"),
    "RICOH",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.032259, 0.024596 },
                  { 0.120968, 0.166419 },
                  { 0.205645, 0.328527 },
                  { 0.604839, 0.790171 },
                  { 1.0, 1.0 } } } },
  { N_ ("olympus like"),
    "OLYMPUS",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.033962, 0.028226 },
                  { 0.249057, 0.439516 },
                  { 0.501887, 0.798387 },
                  { 0.750943, 0.955645 },
                  { 1.0, 1.0 } } } },
  { N_ ("olympus like alternate"),
    "OLYMPUS",
    "E-M%",
    { .points = { { 0.0, 0.0 },
                  { 0.012097, 0.010322 },
                  { 0.072581, 0.167742 },
                  { 0.310484, 0.711291 },
                  { 0.645161, 0.956855 },
                  { 1.0, 1.0 } } } },
  { N_ ("panasonic like"),
    "Panasonic",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.03629, 0.024596 },
                  { 0.120968, 0.166419 },
                  { 0.205645, 0.328527 },
                  { 0.604839, 0.790171 },
                  { 1.0, 1.0 } } } },
  { N_ ("leica like"),
    "Leica",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.036291, 0.024596 },
                  { 0.120968, 0.166419 },
                  { 0.205645, 0.328527 },
                  { 0.604839, 0.790171 },
                  { 1.0, 1.0 } } } },
  { N_ ("kodak easyshare like"),
    "EASTMAN KODAK COMPANY",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.044355, 0.020967 },
                  { 0.133065, 0.154322 },
                  { 0.209677, 0.300301 },
                  { 0.572581, 0.753477 },
                  { 1.0, 1.0 } } } },
  { N_ ("konica minolta like"),
    "MINOLTA",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.020161, 0.010322 },
                  { 0.112903, 0.167742 },
                  { 0.5, 0.711291 },
                  { 0.899194, 0.956855 },
                  { 1.0, 1.0 } } } },
  { N_ ("samsung like"),
    "SAMSUNG",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.040323, 0.029677 },
                  { 0.133065, 0.232258 },
                  { 0.447581, 0.747581 },
                  { 0.842742, 0.967742 },
                  { 1.0, 1.0 } } } },
  { N_ ("fujifilm like"),
    "FUJIFILM",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.028226, 0.029677 },
                  { 0.104839, 0.232258 },
                  { 0.387097, 0.747581 },
                  { 0.754032, 0.967742 },
                  { 1.0, 1.0 } } } },
  { N_ ("nokia like"),
    "Nokia",
    "",
    { .points = { { 0.0, 0.0 },
                  { 0.041825, 0.020161 },
                  { 0.117871, 0.153226 },
                  { 0.319392, 0.5 },
                  { 0.638783, 0.842742 },
                  { 1.0, 1.0 } } } },
};
const std::vector<preset> cameras{
  { N_ ("Nikon D750"),
    "NIKON CORPORATION",
    "NIKON D750",
    { .points = { { 0.0, 0.0 },
                  { 0.018124, 0.026126 },
                  { 0.143357, 0.370145 },
                  { 0.330116, 0.730507 },
                  { 0.457952, 0.853462 },
                  { 0.73495, 0.965061 },
                  { 0.904758, 0.985699 },
                  { 1.0, 1.0 } } } },
  { N_ ("Nikon D5100"),
    "NIKON CORPORATION",
    "NIKON D5100",
    { .points = { { 0.0, 0.0 },           { 0.001113, 0.000506 },
                  { 0.002842, 0.001338 }, { 0.005461, 0.00247 },
                  { 0.011381, 0.006099 }, { 0.013303, 0.007758 },
                  { 0.034638, 0.041119 }, { 0.044441, 0.063882 },
                  { 0.070338, 0.139639 }, { 0.096068, 0.210915 },
                  { 0.137693, 0.310295 }, { 0.206041, 0.432674 },
                  { 0.255508, 0.504447 }, { 0.30277, 0.569576 },
                  { 0.425625, 0.726755 }, { 0.554526, 0.839541 },
                  { 0.621216, 0.882839 }, { 0.702662, 0.927072 },
                  { 0.897426, 0.990984 }, { 1.0, 1.0 } } } },
  { N_ ("Nikon D7000"),
    "NIKON CORPORATION",
    "NIKON D7000",
    { .points = { { 0.0, 0.0 },
                  { 0.001943, 0.00304 },
                  { 0.019814, 0.02881 },
                  { 0.080784, 0.210476 },
                  { 0.1457, 0.383873 },
                  { 0.295961, 0.654041 },
                  { 0.651915, 0.952819 },
                  { 1.0, 1.0 } } } },
  { N_ ("Nikon D7200"),
    "NIKON CORPORATION",
    "NIKON D7200",
    { .points = { { 0.0, 0.0 },
                  { 0.001604, 0.001334 },
                  { 0.007401, 0.005237 },
                  { 0.009474, 0.00689 },
                  { 0.017348, 0.017176 },
                  { 0.032782, 0.044336 },
                  { 0.048033, 0.086548 },
                  { 0.075803, 0.168331 },
                  { 0.109539, 0.273539 },
                  { 0.137373, 0.364645 },
                  { 0.231651, 0.597511 },
                  { 0.323797, 0.736475 },
                  { 0.383796, 0.805797 },
                  { 0.462284, 0.872247 },
                  { 0.549844, 0.918328 },
                  { 0.678855, 0.962361 },
                  { 0.817445, 0.990406 },
                  { 1.0, 1.0 } } } },
  { N_ ("NIKON D7500"),
    "NIKON CORPORATION",
    "NIKON D7500",
    { .points = { { 0.0, 0.0 },
                  { 0.000892, 0.001062 },
                  { 0.00228, 0.001768 },
                  { 0.013983, 0.011368 },
                  { 0.032597, 0.0447 },
                  { 0.050065, 0.097131 },
                  { 0.084129, 0.219954 },
                  { 0.120975, 0.336806 },
                  { 0.17073, 0.473752 },
                  { 0.258677, 0.647113 },
                  { 0.409997, 0.827417 },
                  { 0.499979, 0.889468 },
                  { 0.615564, 0.94196 },
                  { 0.665272, 0.957736 },
                  { 0.832126, 0.991968 },
                  { 1.0, 1.0 } } } },
  { N_ ("Sony DSC-RX100M2"),
    "SONY",
    "DSC-RX100M2",
    { .points = { { 0.0, 0.0 },
                  { 0.015106, 0.008116 },
                  { 0.070077, 0.093725 },
                  { 0.107484, 0.170723 },
                  { 0.191528, 0.341093 },
                  { 0.257996, 0.458453 },
                  { 0.305381, 0.537267 },
                  { 0.326367, 0.569257 },
                  { 0.448067, 0.723742 },
                  { 0.509627, 0.777966 },
                  { 0.676751, 0.898797 },
                  { 1.0, 1.0 } } } },
  { N_ ("Canon EOS 6D"),
    "Canon",
    "Canon EOS 6D",
    { .points = { { 0.0, 0.002917 },
                  { 0.000751, 0.001716 },
                  { 0.006011, 0.004438 },
                  { 0.020286, 0.021725 },
                  { 0.048084, 0.085918 },
                  { 0.093914, 0.233804 },
                  { 0.162284, 0.431375 },
                  { 0.257701, 0.629218 },
                  { 0.384673, 0.800332 },
                  { 0.547709, 0.917761 },
                  { 0.751315, 0.988132 },
                  { 1.0, 0.999943 } } } },
  { N_ ("Fujifilm X100S"),
    "Fujifilm",
    "X100S",
    { .points = { { 0.0, 0.0 },
                  { 0.009145, 0.007905 },
                  { 0.02657, 0.032201 },
                  { 0.131526, 0.289717 },
                  { 0.175858, 0.395263 },
                  { 0.350981, 0.696899 },
                  { 0.614997, 0.959451 },
                  { 1.0, 1.0 } } } },
  { N_ ("Fujifilm X100T"),
    "Fujifilm",
    "X100T",
    { .points = { { 0.0, 0.0 },
                  { 0.009145, 0.007905 },
                  { 0.02657, 0.032201 },
                  { 0.131526, 0.289717 },
                  { 0.175858, 0.395263 },
                  { 0.350981, 0.696899 },
                  { 0.614997, 0.959451 },
                  { 1.0, 1.0 } } } },
  { N_ ("Canon EOS 5D Mark II"),
    "Canon",
    "Canon EOS 5D Mark II",
    { .points = { { 0.0, 0.000366 },
                  { 0.00656, 0.003504 },
                  { 0.02731, 0.029834 },
                  { 0.045915, 0.07023 },
                  { 0.206554, 0.539895 },
                  { 0.442337, 0.872409 },
                  { 0.673263, 0.971703 },
                  { 1.0, 0.999832 } } } },
  { N_ ("Pentax K-5"),
    "Pentax",
    "Pentax K-5",
    { .points = { { 0.0, 0.0 },           { 0.004754, 0.002208 },
                  { 0.009529, 0.004214 }, { 0.023713, 0.013508 },
                  { 0.031866, 0.020352 }, { 0.046734, 0.034063 },
                  { 0.059989, 0.052413 }, { 0.088415, 0.09603 },
                  { 0.13661, 0.190629 },  { 0.17448, 0.256484 },
                  { 0.205192, 0.30743 },  { 0.228896, 0.348447 },
                  { 0.286411, 0.42868 },  { 0.355314, 0.513527 },
                  { 0.440014, 0.607651 }, { 0.567096, 0.732791 },
                  { 0.620597, 0.775968 }, { 0.760355, 0.881828 },
                  { 0.875139, 0.960682 }, { 1.0, 1.0 } } } },
  { N_ ("Nikon D90"),
    "NIKON CORPORATION",
    "NIKON D90",
    { .points = { { 0.0, 0.0 },
                  { 0.011702, 0.012659 },
                  { 0.122918, 0.289973 },
                  { 0.153642, 0.342731 },
                  { 0.246855, 0.510114 },
                  { 0.448958, 0.73382 },
                  { 0.666759, 0.89429 },
                  { 1.0, 1.0 } } } },
  { N_ ("Nikon D800"),
    "NIKON",
    "NIKON D800",
    { .points = { { 0.0, 0.0 },           { 0.001773, 0.001936 },
                  { 0.009671, 0.009693 }, { 0.016754, 0.020617 },
                  { 0.024884, 0.037309 }, { 0.048174, 0.107768 },
                  { 0.056932, 0.139532 }, { 0.085504, 0.233303 },
                  { 0.130378, 0.349747 }, { 0.155476, 0.405445 },
                  { 0.175245, 0.445918 }, { 0.217657, 0.516873 },
                  { 0.308475, 0.668608 }, { 0.375381, 0.754058 },
                  { 0.459858, 0.839909 }, { 0.509567, 0.881543 },
                  { 0.654394, 0.960877 }, { 0.78338, 0.999161 },
                  { 0.85931, 1.0 },       { 1.0, 1.0 } } } },
  { N_ ("Olympus OM-D E-M10 II"),
    "OLYMPUS CORPORATION    ",
    "E-M10MarkII     ",
    { .points = { { 0.0, 0.0 },
                  { 0.005707, 0.004764 },
                  { 0.018944, 0.024456 },
                  { 0.054501, 0.129992 },
                  { 0.075665, 0.211873 },
                  { 0.119641, 0.365771 },
                  { 0.173148, 0.532024 },
                  { 0.247979, 0.668989 },
                  { 0.357597, 0.780138 },
                  { 0.459003, 0.839829 },
                  { 0.626844, 0.904426 },
                  { 0.769425, 0.948541 },
                  { 0.820429, 0.964715 },
                  { 1.0, 1.0 } } } },
};

std::vector<operation_definition<s>::preset>
_presets ()
{
  std::vector<operation_definition<s>::preset> presets;
  for (const auto &entry : manufacturers)
    presets.push_back ({ entry.label, entry.settings });
  presets[1].options.camera = preset_camera{ "", "" };
  for (const auto &entry : cameras)
    presets.push_back (
        { entry.label,
          entry.settings,
          {},
          { .camera = preset_camera{ entry.maker, entry.model } } });
  return presets;
}

bool
_match (std::string_view value, std::string_view pattern)
{
  // basecurve.c:435 substitutes '*' for '%' in an anchored regex. A leading
  // quantifier never matches, and a trailing one makes the last letter
  // optional
  if (pattern.starts_with ('%'))
    return false;
  if (pattern.ends_with ('%'))
    pattern.remove_suffix (2);
  const auto fold = [] (char c)
    { return c >= 'a' && c <= 'z' ? char (c - 'a' + 'A') : c; };
  return std::ranges::starts_with (value, pattern, {}, fold, fold);
}

input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  if (!p.exposure_fusion)
    return next (window);
  const int step = 1 << (fusion_levels (frame) - 1);
  // two radius-2 convolutions at each finer level and the finest detail weight
  auto area = around (window, 4 * step, frame);
  // even a single-level pyramid downsamples for the contrast weight
  const auto alignment = std::max (2, step);
  const auto dx = (area.x - frame.bounds.x) % alignment,
             dy = (area.y - frame.bounds.y) % alignment;
  return { area.x - dx, area.y - dy, area.width + dx, area.height + dy };
}

operation_memory
_memory (const s &p, const operation_frame &)
{
  // one accumulated pyramid, a fine/coarse pair and one replacement band
  return { .fixed_bytes = 65536 * sizeof (float),
           .managed_bytes_per_pixel
           = p.exposure_fusion ? 4 * 4 * sizeof (float) : 0 };
}
}

basecurve_settings
basecurve_defaults (std::string_view make, std::string_view model,
                    bool secondary, bool per_camera,
                    std::string_view alternate_make,
                    std::string_view alternate_model)
{
  if (secondary)
    return manufacturers.front ().settings;
  const auto matches = [&] (const preset &p)
    {
      return (_match (make, p.maker) && _match (model, p.model))
             || (_match (alternate_make, p.maker)
                 && _match (alternate_model, p.model));
    };
  // basecurve.c:467 skips entry zero in both lists, including the D750
  if (per_camera)
    for (const auto &p : cameras | std::views::drop (1) | std::views::reverse)
      if (matches (p))
        return p.settings;
  for (const auto &p :
       manufacturers | std::views::drop (2) | std::views::reverse)
    if (matches (p))
      return p.settings;
  return {};
}

int
fusion_levels (const operation_frame &frame)
{
  int levels = 1;
  const auto length = std::min (frame.bounds.width, frame.bounds.height);
  const auto radius = std::ceil (256 * frame.scale);
  while (levels < 8 && (1 << levels) <= radius && length > 3 * (1 << levels))
    ++levels;
  return levels;
}

extern const operation_spec basecurve_spec = operation_definition<s>{
  .label = N_ ("base curve"),
  .model = color_model::rgb,
  .fields
  = { { .key = "points",
        .value = curve_member<s> (&s::points),
        .label = N_ ("curve"),
        .hidden = true },
      { .key = "interpolation",
        .value = &s::method,
        .label = N_ ("interpolation method"),
        .choices = interpolation_choices (),
        .hidden = true },
      { .key = "preserve_colors",
        .value = &s::preserve_colors,
        .label = N_ ("preserve colors"),
        .choices = preserve_color_choices (),
        .tooltip = N_ ("method to preserve colors when applying contrast") },
      { .key = "exposure_fusion",
        .value = &s::exposure_fusion,
        .label = N_ ("fusion"),
        .choices
        = { N_ ("none"), N_ ("two exposures"), N_ ("three exposures") },
        .tooltip = N_ ("fuse this image stopped up/down a couple of times "
                       "with itself, to compress high dynamic range. expose "
                       "for the highlights before use") },
      { .key = "exposure_stops",
        .value = &s::exposure_stops,
        .label = N_ ("exposure shift"),
        .min = .01f,
        .max = 4,
        .digits = 3,
        .tooltip
        = N_ ("how many stops to shift the individual exposures apart") },
      { .key = "exposure_bias",
        .value = &s::exposure_bias,
        .label = N_ ("exposure bias"),
        .min = -1,
        .max = 1,
        .digits = 3,
        .tooltip = N_ ("whether to shift exposure up or down (-1: reduce "
                       "highlight, +1: reduce shadows)"),
        .hidden = true } },
  .needs = _needs,
  .memory = _memory,
  .order = 44,
  .presets = _presets (),
  .workflow = pixel_workflow::display,
  .preferred =
      [] (const preset_context &c)
    {
      return basecurve_defaults (c.maker, c.model, c.secondary, c.per_camera,
                                 c.alternate_maker, c.alternate_model);
    }
};
}
