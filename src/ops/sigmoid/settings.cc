/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/sigmoid/settings.h"

#include "ir/operation_definition.hpp"

#include <numbers>

namespace dt::ops
{
using s = sigmoid_settings;

static void
_keep_ratio (operation_fields &fields)
{
  fields.emplace ("method", int (sigmoid_method::rgb_ratio));
  fields.emplace ("hue", 1.f);
  fields.emplace ("base", int (sigmoid_primaries::working));
  for (const auto *key :
       { "red_inset", "red_rotation", "green_inset", "green_rotation",
         "blue_inset", "blue_rotation", "purity" })
    fields.emplace (key, 0.f);
}

static field<s>
_attenuation (const char *key, float s::*member, const char *label,
              const char *tip)
{
  return { .key = key,
           .value = member,
           .label = label,
           .max = .99,
           .digits = 1,
           .display_scale = 100,
           .tooltip = tip,
           .soft_max = .5,
           .suffix = "%" };
}

static field<s>
_rotation (const char *key, float s::*member, const char *label,
           const char *tip)
{
  return { .key = key,
           .value = member,
           .label = label,
           .min = -.4,
           .max = .4,
           .digits = 1,
           .display_scale = 180 / std::numbers::pi,
           .tooltip = tip,
           .suffix = "°" };
}

extern const operation_spec sigmoid_spec = operation_definition<s>{
  .label = N_ ("sigmoid"),
  .model = color_model::rgb,
  .fields
  = { { .key = "contrast",
        .value = &s::contrast,
        .label = N_ ("contrast"),
        .min = .1,
        .max = 10,
        .digits = 3,
        .tooltip = N_ ("compression of the applied curve\n"
                       "implicitly defines the supported input dynamic range"),
        .soft_min = .7,
        .soft_max = 3 },
      { .key = "skew",
        .value = &s::skew,
        .label = N_ ("skew"),
        .min = -1,
        .max = 1,
        .tooltip = N_ ("negative values increase contrast in shadows\n"
                       "positive values increase contrast in highlights\n"
                       "the opposite end will see a reduction in contrast") },
      { .key = "white",
        .value = &s::white,
        .label = N_ ("target white"),
        .min = .2,
        .max = 16,
        .display_scale = 100,
        .tooltip = N_ ("the white luminance of the target display or print\n"
                       "use to fade or blow out whites earlier"),
        .soft_min = .5,
        .soft_max = 1,
        .suffix = "%" },
      { .key = "black",
        .value = &s::black,
        .label = N_ ("target black"),
        .max = .15,
        .digits = 4,
        .display_scale = 100,
        .tooltip = N_ ("the black luminance of the target display or print\n"
                       "use for a faded look"),
        .soft_max = .01,
        .suffix = "%" },
      { .key = "method",
        .value = &s::method,
        .label = N_ ("color processing"),
        .choices = { N_ ("per channel"), N_ ("RGB ratio") } },
      { .key = "hue",
        .value = &s::hue,
        .label = N_ ("preserve hue"),
        .display_scale = 100,
        .tooltip
        = N_ ("correct the hue twist introduced by per-channel processing"),
        .suffix = "%" },
      { .key = "base",
        .value = &s::base,
        .label = N_ ("base primaries"),
        .choices = { N_ ("working profile"), N_ ("Rec2020"), N_ ("Display P3"),
                     N_ ("Adobe RGB (compatible)"), N_ ("sRGB") },
        .tooltip = N_ ("primaries to use as the base for these adjustments\n"
                       "'working profile' uses the profile set in 'input "
                       "color profile'") },
      _attenuation ("red_inset", &s::red_inset, N_ ("red attenuation"),
                    N_ ("attenuate the purity of the red primary")),
      _rotation ("red_rotation", &s::red_rotation, N_ ("red rotation"),
                 N_ ("rotate the red primary")),
      _attenuation ("green_inset", &s::green_inset, N_ ("green attenuation"),
                    N_ ("attenuate the purity of the green primary")),
      _rotation ("green_rotation", &s::green_rotation, N_ ("green rotation"),
                 N_ ("rotate the green primary")),
      _attenuation ("blue_inset", &s::blue_inset, N_ ("blue attenuation"),
                    N_ ("attenuate the purity of the blue primary")),
      _rotation ("blue_rotation", &s::blue_rotation, N_ ("blue rotation"),
                 N_ ("rotate the blue primary")),
      { .key = "purity",
        .value = &s::purity,
        .label = N_ ("recover purity"),
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("recover some of the original purity after the inset"),
        .suffix = "%" } },
  .uses_target = true,
  .order = 45.3,
  .presets
  = { { N_ ("scene-referred default"), {} },
      { N_ ("neutral gray"), { .contrast = 1.22f, .skew = .65f } },
      { N_ ("ACES 100-nit like"),
        { .contrast = 1.6f, .skew = -.2f, .hue = 0 } },
      { N_ ("Reinhard"),
        { .contrast = 1, .method = sigmoid_method::rgb_ratio, .hue = 0 } },
      { N_ ("smooth"),
        { .skew = -.2f,
          .hue = 0,
          .base = sigmoid_primaries::rec2020,
          .red_inset = .1f,
          .red_rotation = 2 * std::numbers::pi_v<float> / 180,
          .green_inset = .1f,
          .green_rotation = -std::numbers::pi_v<float> / 180,
          .blue_inset = .15f,
          .blue_rotation = -3 * std::numbers::pi_v<float> / 180 } } },
  .upgrades = { _keep_ratio },
  .workflow = pixel_workflow::sigmoid
};
}
