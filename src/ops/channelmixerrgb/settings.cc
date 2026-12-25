/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = channelmixerrgb_settings;
extern const operation_spec channelmixerrgb_spec = operation_definition<s>{
  .label = "color calibration",
  .model = color_model::rgb,
  .fields = { { .key = "illuminant",
                .value = &s::illuminant,
                .label = "illuminant",
                .choices = { "as shot in camera", "custom" } },
              { "x", &s::x, "x chromaticity", .15, .7, .0001, 4 },
              { "y", &s::y, "y chromaticity", .15, .7, .0001, 4 } },
  .valid = [] (const s &p) { return p.x + p.y < 1; },
  .order = 28.5,
  .lacks =
      [] (const s &p, input_kind kind)
    {
      return p.illuminant != scene_illuminant::custom
                     && (kind == input_kind::rgb
                         || kind == input_kind::monochrome)
                 ? N_ ("the white balance of a raw file")
                 : nullptr;
    }
};
}
