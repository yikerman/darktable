/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorbalancergb/settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
using s = colorbalancergb_settings;
using v = colorbalancergb_view;

std::array<float, 3>
s::mask_parameters () const
{
  return { 2 + 2 * shadows_weight, 2 + 2 * highlights_weight,
           std::pow (std::max (mask_gray_fulcrum, 1e-9f),
                     .4101205819200422f) };
}

static field<s>
_percent (const char *key, float s::*member, const char *label,
          const char *tooltip, double low = -1, double high = 1,
          double min = -1, double max = 1)
{
  return { .key = key,
           .value = member,
           .label = label,
           .min = min,
           .max = max,
           .display_scale = 100,
           .tooltip = tooltip,
           .soft_min = low,
           .soft_max = high,
           .suffix = "%" };
}

static std::vector<field<s>>
_fields ()
{
  return {
    { .key = "hue_angle",
      .value = &s::hue_angle,
      .label = N_ ("hue shift"),
      .min = -180,
      .max = 180,
      .tooltip = N_ ("rotate all hues by an angle, at the same luminance"),
      .suffix = "°" },
    _percent ("vibrance", &s::vibrance, N_ ("global vibrance"),
              N_ ("increase colorfulness mostly on low-chroma colors"), -0.5,
              0.5),
    _percent ("contrast", &s::contrast, N_ ("contrast"),
              N_ ("increase the contrast at constant chromaticity"), -0.5,
              0.5),
    _percent ("chroma_global", &s::chroma_global, N_ ("global chroma"),
              N_ ("increase colorfulness at same luminance globally"), -0.5,
              0.5),
    _percent (
        "chroma_shadows", &s::chroma_shadows, N_ ("shadows"),
        N_ ("increase colorfulness at same luminance mostly in shadows")),
    _percent (
        "chroma_midtones", &s::chroma_midtones, N_ ("mid-tones"),
        N_ ("increase colorfulness at same luminance mostly in mid-tones")),
    _percent (
        "chroma_highlights", &s::chroma_highlights, N_ ("highlights"),
        N_ ("increase colorfulness at same luminance mostly in highlights")),
    _percent ("saturation_global", &s::saturation_global,
              N_ ("global saturation"),
              N_ ("add or remove saturation by an absolute amount")),
    _percent ("saturation_shadows", &s::saturation_shadows, N_ ("shadows"),
              N_ ("increase or decrease saturation proportionally to the "
                  "original pixel saturation")),
    _percent ("saturation_midtones", &s::saturation_midtones, N_ ("mid-tones"),
              N_ ("increase or decrease saturation proportionally to the "
                  "original pixel saturation")),
    _percent ("saturation_highlights", &s::saturation_highlights,
              N_ ("highlights"),
              N_ ("increase or decrease saturation proportionally to the "
                  "original pixel saturation")),
    _percent ("brilliance_global", &s::brilliance_global,
              N_ ("global brilliance"),
              N_ ("add or remove brilliance by an absolute amount")),
    _percent ("brilliance_shadows", &s::brilliance_shadows, N_ ("shadows"),
              N_ ("increase or decrease brilliance proportionally to the "
                  "original pixel brilliance")),
    _percent ("brilliance_midtones", &s::brilliance_midtones, N_ ("mid-tones"),
              N_ ("increase or decrease brilliance proportionally to the "
                  "original pixel brilliance")),
    _percent ("brilliance_highlights", &s::brilliance_highlights,
              N_ ("highlights"),
              N_ ("increase or decrease brilliance proportionally to the "
                  "original pixel brilliance")),
    _percent ("global_Y", &s::global_Y, N_ ("luminance"),
              N_ ("global luminance offset"), -0.05, 0.05),
    { .key = "global_H",
      .value = &s::global_H,
      .label = N_ ("hue"),
      .min = 0,
      .max = 360,
      .tooltip = N_ ("hue of the global color offset"),
      .suffix = "°" },
    _percent ("global_C", &s::global_C, N_ ("chroma"),
              N_ ("chroma of the global color offset"), 0, 0.01, 0, 1),
    _percent ("shadows_Y", &s::shadows_Y, N_ ("luminance"),
              N_ ("luminance gain in shadows")),
    { .key = "shadows_H",
      .value = &s::shadows_H,
      .label = N_ ("hue"),
      .min = 0,
      .max = 360,
      .tooltip = N_ ("hue of the color gain in shadows"),
      .suffix = "°" },
    _percent ("shadows_C", &s::shadows_C, N_ ("chroma"),
              N_ ("chroma of the color gain in shadows"), 0, 0.5, 0, 1),
    _percent ("highlights_Y", &s::highlights_Y, N_ ("luminance"),
              N_ ("luminance gain in highlights"), -0.5, 0.5),
    { .key = "highlights_H",
      .value = &s::highlights_H,
      .label = N_ ("hue"),
      .min = 0,
      .max = 360,
      .tooltip = N_ ("hue of the color gain in highlights"),
      .suffix = "°" },
    _percent ("highlights_C", &s::highlights_C, N_ ("chroma"),
              N_ ("chroma of the color gain in highlights"), 0, 0.2, 0, 1),
    _percent ("midtones_Y", &s::midtones_Y, N_ ("luminance"),
              N_ ("luminance exponent in mid-tones"), -0.25, 0.25),
    { .key = "midtones_H",
      .value = &s::midtones_H,
      .label = N_ ("hue"),
      .min = 0,
      .max = 360,
      .tooltip = N_ ("hue of the color exponent in mid-tones"),
      .suffix = "°" },
    _percent ("midtones_C", &s::midtones_C, N_ ("chroma"),
              N_ ("chroma of the color exponent in mid-tones"), 0, 0.1, 0, 1),
    { .key = "saturation_formula",
      .value = &s::formula,
      .label = N_ ("saturation formula"),
      .choices = { N_ ("JzAzBz (2021)"), N_ ("darktable UCS (2022)") },
      .tooltip = N_ (
          "choose in which uniform color space the saturation is computed") },
    _percent ("shadows_weight", &s::shadows_weight, N_ ("shadows fall-off"),
              N_ ("weight of the shadows over the whole tonal range"), 0, 3, 0,
              3),
    _percent ("mask_gray_fulcrum", &s::mask_gray_fulcrum,
              N_ ("mask middle-gray fulcrum"),
              N_ ("position of the middle-gray reference for masking"), 0, 1,
              0, 1),
    _percent (
        "highlights_weight", &s::highlights_weight, N_ ("highlights fall-off"),
        N_ ("weights of highlights over the whole tonal range"), 0, 3, 0, 3),
    { .key = "white_fulcrum",
      .value = &s::white_fulcrum,
      .label = N_ ("white fulcrum"),
      .min = -16,
      .max = 16,
      .tooltip
      = N_ ("peak white luminance value used to normalize the power function"),
      .soft_min = -2,
      .soft_max = 2,
      .suffix = " EV" },
    _percent (
        "gray_fulcrum", &s::gray_fulcrum, N_ ("contrast gray fulcrum"),
        N_ ("peak gray luminance value used to normalize the power function"),
        0.1, 0.5, 0, 1),
  };
}

extern const operation_spec colorbalancergb_spec = operation_definition<s>{
  .label = N_ ("color balance rgb"),
  .model = color_model::rgb,
  .fields = _fields (),
  .memory = [] (const s &, const operation_frame &)
    { return operation_memory{ .fixed_bytes = 512 * sizeof (float) }; },
  .order = 41.5,
  .presets = { { N_ ("basic colorfulness | legacy"),
                 { .chroma_global = .2f,
                   .saturation_shadows = .1f,
                   .saturation_midtones = .05f,
                   .saturation_highlights = -.05f,
                   .formula = saturation_formula::jzazbz } },
               { N_ ("basic colorfulness | natural skin"),
                 { .saturation_global = .2f,
                   .saturation_shadows = .3f,
                   .saturation_highlights = -.5f } },
               { N_ ("basic colorfulness | vibrant colors"),
                 { .saturation_global = .2f,
                   .saturation_shadows = .5f,
                   .saturation_highlights = -.25f } },
               { N_ ("basic colorfulness | standard"),
                 { .saturation_global = .2f,
                   .saturation_shadows = .25f,
                   .saturation_highlights = -.25f } } },
  .view = parameters<v> ({ { .key = "mask",
                             .value = &v::mask,
                             .label = N_ ("display mask"),
                             .min = 1,
                             .max = 3,
                             .step = 1 },
                           { .key = "size",
                             .value = &v::size,
                             .label = N_ ("checkerboard size"),
                             .min = 2,
                             .max = 32,
                             .step = 1 },
                           { .key = "scale",
                             .value = &v::scale,
                             .label = N_ ("preview scale"),
                             .min = 1e-6,
                             .max = 2 },
                           { .key = "first",
                             .value = &v::first,
                             .label = N_ ("checkerboard color 1") },
                           { .key = "second",
                             .value = &v::second,
                             .label = N_ ("checkerboard color 2") } })
};
}
