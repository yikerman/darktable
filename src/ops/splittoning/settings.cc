/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_binding.h"

namespace dt::ops
{
namespace
{
operation_preset
_preset (const char *label, float shadow, float shadow_sat, float highlight,
         float highlight_sat, float balance, float compress)
{
  return { label,
           { { "shadow_hue", shadow / 360 },
             { "shadow_saturation", shadow_sat },
             { "highlight_hue", highlight / 360 },
             { "highlight_saturation", highlight_sat },
             { "balance", balance },
             { "compress", compress } } };
}
}

extern const operation_spec splittoning_spec{
  .name = "splittoning",
  .label = "split-toning",
  .model = color_model::rgb,
  .fields = { { "shadow_hue",
                "shadow hue (°)",
                0.f,
                0,
                1,
                1. / 360,
                2,
                {},
                360,
                "select the hue tone" },
              { "shadow_saturation",
                "shadow saturation",
                .5f,
                0,
                1,
                .01,
                3,
                {},
                1,
                "select the saturation tone" },
              { "highlight_hue",
                "highlight hue (°)",
                .2f,
                0,
                1,
                1. / 360,
                2,
                {},
                360,
                "select the hue tone" },
              { "highlight_saturation",
                "highlight saturation",
                .5f,
                0,
                1,
                .01,
                3,
                {},
                1,
                "select the saturation tone" },
              { "balance",
                "balance (%)",
                50.f,
                0,
                100,
                1,
                4,
                {},
                1,
                "balance shadows and highlights" },
              { "compress",
                "compress (%)",
                33.f,
                0,
                100,
                1,
                2,
                {},
                1,
                "preserve mid-tones" } },
  .presets
  = { _preset ("authentic sepia", 26, .92f, 40, .92f, 37, 0),
      _preset ("authentic cyanotype", 220, .64f, 220, .64f, 100, 5.22f),
      _preset ("authentic platinotype", 13, .42f, 13, .42f, 0, 0),
      _preset ("chocolate brown", 28, .39f, 28, .08f, 40, 0) }
};
}
