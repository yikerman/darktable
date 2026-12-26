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
static std::optional<exposure_settings>
_initial (const input_facts &facts)
{
  if (!facts.mosaic ())
    return {};
  return default_exposure (true, true, facts.kind () == input_kind::monochrome,
                           facts.baseline_exposure);
}

using s = exposure_settings;
extern const operation_spec exposure_spec = operation_definition<s>{
  .label = "exposure",
  .model = color_model::rgb,
  .fields
  = { { .key = "ev",
        .value = &s::ev,
        .label = "exposure",
        .min = -18,
        .max = 18,
        .digits = 3,
        .soft_min = -3,
        .soft_max = 4,
        .suffix = " EV" },
      { .key = "black",
        .value = &s::black,
        .label = "black level correction",
        .min = -1,
        .max = 1,
        .digits = 4,
        .soft_min = -.1,
        .soft_max = .1 },
      { "deflicker", &s::deflicker, "automatic exposure" },
      { .key = "percentile",
        .value = &s::percentile,
        .label = "percentile",
        .max = 100,
        .suffix = "%" },
      { .key = "target",
        .value = &s::target,
        .label = "target level",
        .min = -18,
        .max = 18,
        .suffix = " EV" },
      { "compensate_bias", &s::compensate_bias, "compensate camera exposure" },
      { "compensate_highlights", &s::compensate_highlights,
        "compensate highlight preservation" } },
  // black stays below the white
  .valid = [] (const s &p) { return p.black < std::exp2 (-p.ev); },
  .order = 21,
  .initial = _initial,
  .lacks =
      [] (const s &p, const input_traits &original)
    {
      return p.deflicker && original.kind == input_kind::rgb
                 ? N_ ("the histogram of a raw file")
                 : nullptr;
    },
  .histogram = [] (const s &p) { return p.deflicker; }
};
}
