/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "ops/exposure/edit.h"

#include "ir/operation_definition.hpp"

#include <cmath>

namespace dt::ops
{
static std::optional<initial_settings<exposure_settings>>
_initial (const input_facts &facts)
{
  if (!facts.raw ())
    return {};
  return initial_settings{ default_exposure (
      true, true, facts.kind () == input_kind::monochrome,
      facts.baseline_exposure) };
}

static sensor_levels
_saturation (const exposure_settings &p, const operation_frame &frame,
             const sensor_levels &input)
{
  if (p.deflicker && !p.measured)
    return input;
  const float scale
      = resolve_exposure (p, camera_exposure (*frame.facts), p.measured).scale;
  auto output = input;
  for (int c = 0; c < 3; ++c)
    output[c] *= scale;
  return output;
}

static void
_keep_gain (operation_fields &fields)
{
  fields.emplace ("gain_after_black", true);
}

using s = exposure_settings;
extern const operation_spec exposure_spec = operation_definition<s>{
  .label = N_ ("exposure"),
  .model = color_model::rgb,
  .fields = { { .key = "ev",
                .value = &s::ev,
                .label = N_ ("exposure"),
                .min = -18,
                .max = 18,
                .digits = 3,
                .soft_min = -3,
                .soft_max = 4,
                .suffix = " EV" },
              { .key = "black",
                .value = &s::black,
                .label = N_ ("black level correction"),
                .min = -1,
                .max = 1,
                .digits = 4,
                .soft_min = -.1,
                .soft_max = .1 },
              { "deflicker", &s::deflicker, N_ ("mode") },
              { .key = "percentile",
                .value = &s::percentile,
                .label = N_ ("percentile"),
                .max = 100,
                .suffix = "%" },
              { .key = "target",
                .value = &s::target,
                .label = N_ ("target level"),
                .min = -18,
                .max = 18,
                .suffix = " EV" },
              { "compensate_bias", &s::compensate_bias,
                N_ ("compensate camera exposure") },
              { "compensate_highlights", &s::compensate_highlights,
                N_ ("compensate highlight preservation") },
              { .key = "gain_after_black",
                .value = &s::gain_after_black,
                .label = N_ ("apply gain after black correction"),
                .hidden = true } },
  .valid =
      [] (const s &p)
    {
      return !p.gain_after_black || p.deflicker || p.black < std::exp2 (-p.ev);
    },
  .order = 21,
  .initial = _initial,
  .lacks =
      [] (const s &p, const input_traits &original)
    {
      return p.deflicker
                     && (original.kind == input_kind::rgb
                         || original.kind == input_kind::linear_raw)
                 ? N_ ("the histogram of a raw file")
                 : nullptr;
    },
  .saturation = _saturation,
  .histogram = [] (const s &p) { return p.deflicker && !p.measured; },
  .reading = reading_domain::summary,
  .presets = { { N_ ("magic lantern defaults"),
                 { .deflicker = true, .compensate_highlights = false } } },
  .upgrades = { _keep_gain },
  .scene_default = true,
  .preferred =
      [] (const preset_context &c)
    {
      return default_exposure (!c.secondary, c.scene,
                               c.kind == input_kind::monochrome, c.baseline);
    }
};
}
