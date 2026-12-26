/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/camera.h"

namespace dt::ops
{
using s = channelmixerrgb_settings;

static std::optional<s>
_initial (const input_facts &facts)
{
  const auto original = facts.traits ();
  return original.color_sensor () && original.color == sensor_color::as_shot
             ? std::optional{ s{ .illuminant = scene_illuminant::as_shot } }
             : std::nullopt;
}

extern const operation_spec channelmixerrgb_spec = operation_definition<s>{
  .label = "color calibration",
  .model = color_model::rgb,
  .fields = { { .key = "illuminant",
                .value = &s::illuminant,
                .label = "illuminant",
                .choices = { "as shot in camera", "custom" } },
              { "x", &s::x, "x chromaticity", .15, .7, .0001, 4 },
              { "y", &s::y, "y chromaticity", .15, .7, .0001, 4 } },
  .valid = [] (const s &p) { return usable_light (p.x, p.y); },
  .order = 28.5,
  .initial = _initial,
  .lacks =
      [] (const s &p, const input_traits &original)
    {
      return p.illuminant == scene_illuminant::as_shot
                     && original.color != sensor_color::as_shot
                 ? N_ ("the white balance of a raw file")
                 : nullptr;
    },
  // D65 changes nothing, so it adapts no light
  .unique =
      [] (const s &p)
    {
      return p.illuminant == scene_illuminant::as_shot || p.x != s{}.x
             || p.y != s{}.y;
    }
};
}
