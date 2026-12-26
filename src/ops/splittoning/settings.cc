/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/splittoning/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = splittoning_settings;
extern const operation_spec splittoning_spec = operation_definition<s>{
  .label = "split-toning",
  .model = color_model::rgb,
  .fields
  = { { .key = "shadow_hue",
        .value = &s::shadow_hue,
        .label = "hue",
        .display_scale = 360,
        .tooltip = "select the hue tone",
        .suffix = "°" },
      { .key = "shadow_saturation",
        .value = &s::shadow_saturation,
        .label = "saturation",
        .tooltip = "select the saturation tone" },
      { .key = "highlight_hue",
        .value = &s::highlight_hue,
        .label = "hue",
        .display_scale = 360,
        .tooltip = "select the hue tone",
        .suffix = "°" },
      { .key = "highlight_saturation",
        .value = &s::highlight_saturation,
        .label = "saturation",
        .tooltip = "select the saturation tone" },
      { .key = "balance",
        .value = &s::balance,
        .label = "balance",
        .max = 100,
        .digits = 4,
        .tooltip = "the balance of center of split-toning" },
      { .key = "compress",
        .value = &s::compress,
        .label = "compress",
        .max = 100,
        .tooltip
        = "compress the effect on highlights/shadows and\npreserve mid-tones",
        .suffix = "%" } },
  .order = 67,
  .presets
  = { { "authentic sepia", { 26.f / 360, .92f, 40.f / 360, .92f, 37, 0 } },
      { "authentic cyanotype",
        { 220.f / 360, .64f, 220.f / 360, .64f, 100, 5.22f } },
      { "authentic platinotype",
        { 13.f / 360, .42f, 13.f / 360, .42f, 0, 0 } },
      { "chocolate brown", { 28.f / 360, .39f, 28.f / 360, .08f, 40, 0 } } }
};
}
