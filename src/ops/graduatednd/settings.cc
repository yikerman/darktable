/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/graduatednd/settings.h"
#include "ir/operation_definition.hpp"

#include <limits>

namespace dt::ops
{
using s = graduatednd_settings;
namespace
{
constexpr float extent = std::numeric_limits<float>::max ();
}
extern const operation_spec graduatednd_spec = operation_definition<s>{
  .label = N_ ("graduated density"),
  .model = color_model::rgb,
  .fields
  = { { .key = "density",
        .value = &s::density,
        .label = N_ ("density"),
        .min = -8,
        .max = 8,
        .step = .1,
        .tooltip = N_ ("the density in EV for the filter"),
        .suffix = N_ (" EV") },
      { .key = "hardness",
        .value = &s::hardness,
        .label = N_ ("hardness"),
        .max = 100,
        .step = 1,
        .tooltip = N_ ("hardness of graduation:\n0% = soft, 100% = hard"),
        .suffix = "%" },
      { .key = "rotation",
        .value = &s::rotation,
        .label = N_ ("rotation"),
        .min = -180,
        .max = 180,
        .tooltip = N_ ("rotation of filter -180 to 180 degrees"),
        .suffix = "°" },
      { .key = "offset",
        .value = &s::offset,
        .label = N_ ("offset"),
        .min = -extent,
        .max = extent,
        .hidden = true },
      { .key = "hue",
        .value = &s::hue,
        .label = N_ ("hue"),
        .display_scale = 360,
        .tooltip = N_ ("select the hue tone of filter"),
        .suffix = "°" },
      { .key = "saturation",
        .value = &s::saturation,
        .label = N_ ("saturation"),
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("select the saturation of filter"),
        .suffix = "%" } },
  .order = 25,
  .presets
  = { { N_ ("neutral gray | ND2 (soft)"), { 1 } },
      { N_ ("neutral gray | ND4 (soft)"), { 2 } },
      { N_ ("neutral gray | ND8 (soft)"), { 3 } },
      { N_ ("neutral gray | ND2 (hard)"), { 1, 75 } },
      { N_ ("neutral gray | ND4 (hard)"), { 2, 75 } },
      { N_ ("neutral gray | ND8 (hard)"), { 3, 75 } },
      { N_ ("tinted | orange ND2 (soft)"), { 1, 0, 0, 50, .102439f, .8f } },
      { N_ ("tinted | yellow ND2 (soft)"), { 1, 0, 0, 50, .151220f, .5f } },
      { N_ ("tinted | purple ND2 (soft)"), { 1, 0, 0, 50, .824390f, .5f } },
      { N_ ("tinted | green ND2 (soft)"), { 1, 0, 0, 50, .302439f, .5f } },
      { N_ ("tinted | red ND2 (soft)"), { 1, 0, 0, 50, 0, .5f } },
      { N_ ("tinted | blue ND2 (soft)"), { 1, 0, 0, 50, .663415f, .5f } },
      { N_ ("tinted | brown ND4 (soft)"), { 2, 0, 0, 50, .082927f, .25f } } }
};
}
