/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/negadoctor/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = negadoctor_settings;
namespace
{
field<s>
_base (const char *key, const char *label, int channel)
{
  return { .key = key,
           .value = [channel] (auto &p) -> auto & { return p.base[channel]; },
           .label = label,
           .min = .00001,
           .max = 1.5,
           .display_scale = 100,
           .tooltip
           = N_ ("adjust the color and shade of the film transparent base.\n"
                 "this value depends on the film material,\n"
                 "the chemical fog produced while developing the film,\n"
                 "and the scanner white balance"),
           .suffix = "%" };
}

field<s>
_balance (const char *key, const char *label, s::rgb s::*member, int channel)
{
  return {
    .key = key,
    .value = [member, channel] (auto &p) -> auto &
      { return (p.*member)[channel]; },
    .label = label,
    .min = .25,
    .max = 2,
    .tooltip
    = member == &s::shadows
          ? N_ ("correct the color cast in shadows so blacks are\n"
                "truly achromatic. setting this value before\n"
                "the highlights illuminant white balance will help\n"
                "recovering the global white balance in difficult cases")
          : N_ ("correct the color of the illuminant so whites are\n"
                "truly achromatic. setting this value after\n"
                "the shadows color cast will help\n"
                "recovering the global white balance in difficult cases")
  };
}
}

extern const operation_spec negadoctor_spec = operation_definition<s>{
  .label = N_ ("negadoctor"),
  .model = color_model::rgb,
  .fields
  = { { .key = "film_stock",
        .value = &s::stock,
        .label = N_ ("film stock"),
        .choices = { N_ ("black and white film"), N_ ("color film") },
        .tooltip = N_ ("toggle on or off the color controls") },
      _base ("base_red", N_ ("D min red component"), 0),
      _base ("base_green", N_ ("D min green component"), 1),
      _base ("base_blue", N_ ("D min blue component"), 2),
      { .key = "dmax",
        .value = &s::dmax,
        .label = N_ ("D max"),
        .min = .1,
        .max = 6,
        .tooltip = N_ ("maximum density of the film, corresponding to white "
                       "after inversion.\n"
                       "this value depends on the film specifications, the "
                       "developing process,\n"
                       "the dynamic range of the scene and the scanner "
                       "exposure settings"),
        .suffix = " dB" },
      { .key = "offset",
        .value = &s::offset,
        .label = N_ ("scan exposure bias"),
        .min = -1,
        .tooltip = N_ (
            "correct the exposure of the scanner, for all RGB channels,\n"
            "before the inversion, so blacks are neither clipped or too pale"),
        .suffix = " dB" },
      _balance ("shadows_red", N_ ("shadows red offset"), &s::shadows, 0),
      _balance ("shadows_green", N_ ("shadows green offset"), &s::shadows, 1),
      _balance ("shadows_blue", N_ ("shadows blue offset"), &s::shadows, 2),
      _balance ("illuminant_red", N_ ("illuminant red gain"), &s::illuminant,
                0),
      _balance ("illuminant_green", N_ ("illuminant green gain"),
                &s::illuminant, 1),
      _balance ("illuminant_blue", N_ ("illuminant blue gain"), &s::illuminant,
                2),
      { .key = "black",
        .value = &s::black,
        .label = N_ ("paper black (density correction)"),
        .min = -.5,
        .max = .5,
        .display_scale = 100,
        .tooltip
        = N_ ("correct the density of black after the inversion,\n"
              "to adjust the global contrast while avoiding clipping shadows"),
        .suffix = "%" },
      { .key = "gamma",
        .value = &s::gamma,
        .label = N_ ("paper grade (gamma)"),
        .min = 1,
        .max = 8,
        .tooltip
        = N_ ("select the grade of the virtual paper, which is actually\n"
              "equivalent to applying a gamma. it compensates the film D max\n"
              "and recovers the contrast. use a high grade for high D max") },
      { .key = "soft_clip",
        .value = &s::soft_clip,
        .label = N_ ("paper gloss (specular highlights)"),
        .min = .0001,
        .display_scale = 100,
        .tooltip
        = N_ ("gradually compress specular highlights past this value\n"
              "to avoid clipping while pushing the exposure for mid-tones.\n"
              "this somewhat reproduces the behavior of matte paper"),
        .suffix = "%" },
      { .key = "ev",
        .value = &s::ev,
        .label = N_ ("print exposure adjustment"),
        .min = -1,
        .tooltip
        = N_ ("correct the printing exposure after inversion to adjust\n"
              "the global contrast and avoid clipping highlights"),
        .suffix = N_ (" EV") } },
  .order = 28.54,
  .presets
  = { { N_ ("color film"), { .base = { 1.13f, .49f, .27f }, .dmax = 1.6f } },
      { N_ ("black and white film"),
        { .stock = film_stock::monochrome,
          .base = { 1, 1, 1 },
          .dmax = 2.2f,
          .gamma = 5,
          .ev = 0 } } },
  .instances = instance_policy::single
};
}
