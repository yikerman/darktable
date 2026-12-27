/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/primaries/settings.h"
#include "ir/operation_definition.hpp"

#include <numbers>

namespace dt::ops
{
namespace
{
using s = primaries_settings;
constexpr double pi = std::numbers::pi;
constexpr double degree = pi / 180;

field<s>
hue (const char *key, float s::*value, const char *label, const char *tooltip,
     double soft_limit)
{
  return { .key = key,
           .value = value,
           .label = label,
           .min = -pi,
           .max = pi,
           .digits = 1,
           .display_scale = 1 / degree,
           .tooltip = tooltip,
           .soft_min = -soft_limit,
           .soft_max = soft_limit,
           .suffix = "°" };
}

field<s>
purity (const char *key, float s::*value, const char *label,
        const char *tooltip)
{
  return { .key = key,
           .value = value,
           .label = label,
           .min = -.99,
           .max = 4,
           .digits = 1,
           .display_scale = 100,
           .tooltip = tooltip,
           .soft_min = -.5,
           .soft_max = .5,
           .suffix = "%" };
}
}

extern const operation_spec primaries_spec = operation_definition<s>{
  .label = N_ ("rgb primaries"),
  .model = color_model::rgb,
  .fields = { hue ("red_hue", &s::red_hue, N_ ("red hue"),
                   N_ ("shift red towards yellow or magenta"), 20 * degree),
              purity ("red_purity", &s::red_purity, N_ ("red purity"),
                      N_ ("red primary purity")),
              hue ("green_hue", &s::green_hue, N_ ("green hue"),
                   N_ ("shift green towards cyan or yellow"), 20 * degree),
              purity ("green_purity", &s::green_purity, N_ ("green purity"),
                      N_ ("green primary purity")),
              hue ("blue_hue", &s::blue_hue, N_ ("blue hue"),
                   N_ ("shift blue towards magenta or cyan"), 20 * degree),
              purity ("blue_purity", &s::blue_purity, N_ ("blue purity"),
                      N_ ("blue primary purity")),
              hue ("achromatic_tint_hue", &s::achromatic_tint_hue,
                   N_ ("tint hue"), N_ ("tint hue"), pi),
              { .key = "achromatic_tint_purity",
                .value = &s::achromatic_tint_purity,
                .label = N_ ("tint purity"),
                .min = 0,
                .max = .99,
                .digits = 1,
                .display_scale = 100,
                .tooltip = N_ ("tint purity"),
                .soft_max = .2,
                .suffix = "%" } },
  .order = 28.6
};
}
