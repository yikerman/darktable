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
  .fields = { { .key = "shadow_hue",
                .value = &s::shadow_hue,
                .label = "shadow hue (°)",
                .max = 1,
                .step = 1. / 360,
                .digits = 2,
                .display_scale = 360,
                .tooltip = "select the hue tone" },
              { .key = "shadow_saturation",
                .value = &s::shadow_saturation,
                .label = "shadow saturation",
                .max = 1,
                .step = .01,
                .digits = 3,
                .tooltip = "select the saturation tone" },
              { .key = "highlight_hue",
                .value = &s::highlight_hue,
                .label = "highlight hue (°)",
                .max = 1,
                .step = 1. / 360,
                .digits = 2,
                .display_scale = 360,
                .tooltip = "select the hue tone" },
              { .key = "highlight_saturation",
                .value = &s::highlight_saturation,
                .label = "highlight saturation",
                .max = 1,
                .step = .01,
                .digits = 3,
                .tooltip = "select the saturation tone" },
              { .key = "balance",
                .value = &s::balance,
                .label = "balance (%)",
                .max = 100,
                .step = 1,
                .digits = 4,
                .tooltip = "balance shadows and highlights" },
              { .key = "compress",
                .value = &s::compress,
                .label = "compress (%)",
                .max = 100,
                .step = 1,
                .digits = 2,
                .tooltip = "preserve mid-tones" } },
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
