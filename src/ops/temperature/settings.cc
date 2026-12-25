/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/temperature/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
static std::optional<temperature_settings>
_initial (const input_facts &facts)
{
  if (!facts.mosaic () || facts.kind () == input_kind::monochrome)
    return {};
  temperature_settings p;
  if (const auto &neutral = facts.as_shot_neutral)
    {
      p.red = (*neutral)[1] / (*neutral)[0];
      p.blue = (*neutral)[1] / (*neutral)[2];
      if (facts.fourth)
        p.various = (*neutral)[1] / facts.fourth->neutral;
    }
  return p;
}

static sensor_levels
_saturation (const temperature_settings &p, const sensor_levels &level)
{
  return { level[0] * p.red, level[1] * p.green, level[2] * p.blue,
           level[3] * p.various };
}

using s = temperature_settings;
extern const operation_spec temperature_spec = operation_definition<s>{
  .label = "white balance",
  .model = color_model::none,
  .fields = { { .key = "red",
                .value = &s::red,
                .label = "red",
                .min = 1e-6,
                .max = 1e6,
                .step = .001,
                .digits = 3,
                .soft_min = .1,
                .soft_max = 8 },
              { .key = "green",
                .value = &s::green,
                .label = "green",
                .min = 1e-6,
                .max = 1e6,
                .step = .001,
                .digits = 3,
                .soft_min = .1,
                .soft_max = 8 },
              { .key = "blue",
                .value = &s::blue,
                .label = "blue",
                .min = 1e-6,
                .max = 1e6,
                .step = .001,
                .digits = 3,
                .soft_min = .1,
                .soft_max = 8 },
              { .key = "various",
                .value = &s::various,
                .label = "fourth color",
                .min = 1e-6,
                .max = 1e6,
                .step = .001,
                .digits = 3,
                .soft_min = .1,
                .soft_max = 8 } },
  .order = 3,
  .initial = _initial,
  .lacks =
      [] (const s &, input_kind kind)
    {
      return kind == input_kind::rgb || kind == input_kind::monochrome
                 ? N_ ("a color sensor")
                 : nullptr;
    },
  .saturation = _saturation
};
}
