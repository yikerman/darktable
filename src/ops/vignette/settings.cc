/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/vignette/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = vignette_settings;
extern const operation_spec vignette_spec = operation_definition<s>{
  .label = N_ ("vignetting"),
  .model = color_model::rgb,
  .fields
  = { { .key = "scale",
        .value = &s::scale,
        .label = N_ ("fall-off start"),
        .max = 200,
        .tooltip = N_ ("the radii scale of vignette for start of fall-off"),
        .suffix = "%" },
      { .key = "falloff_scale",
        .value = &s::falloff_scale,
        .label = N_ ("fall-off radius"),
        .max = 200,
        .tooltip = N_ ("the radii scale of vignette for end of fall-off"),
        .suffix = "%" },
      { .key = "brightness",
        .value = &s::brightness,
        .label = N_ ("brightness"),
        .min = -1,
        .digits = 3,
        .tooltip = N_ ("strength of effect on brightness") },
      { .key = "saturation",
        .value = &s::saturation,
        .label = N_ ("saturation"),
        .min = -1,
        .digits = 3,
        .tooltip = N_ ("strength of effect on saturation") },
      { .key = "center_x",
        .value = &s::center_x,
        .label = N_ ("horizontal center"),
        .min = -1,
        .digits = 3,
        .tooltip = N_ ("horizontal offset of center of the effect") },
      { .key = "center_y",
        .value = &s::center_y,
        .label = N_ ("vertical center"),
        .min = -1,
        .digits = 3,
        .tooltip = N_ ("vertical offset of center of the effect") },
      { .key = "shape",
        .value = &s::shape,
        .label = N_ ("shape"),
        .max = 5,
        .tooltip = N_ ("shape factor\n0 produces a rectangle\n1 produces a "
                       "circle or ellipse\n2 produces a diamond") },
      { .key = "autoratio",
        .value = &s::autoratio,
        .label = N_ ("automatic ratio"),
        .tooltip
        = N_ ("enable to have the ratio automatically follow the image size"),
        .hidden = true },
      { .key = "whratio",
        .value = &s::whratio,
        .label = N_ ("width/height ratio"),
        .max = 2,
        .digits = 3,
        .tooltip = N_ ("width-to-height ratio") },
      { .key = "dithering",
        .value = &s::dithering,
        .label = N_ ("dithering"),
        .choices = { N_ ("off"), N_ ("8-bit output"), N_ ("16-bit output") },
        .tooltip = N_ ("add some level of random noise to prevent banding") },
      { .key = "unbound",
        .value = &s::unbound,
        .label = N_ ("unbounded"),
        .hidden = true } },
  .order = 68,
  .presets = { { N_ ("lomo"),
                 { .scale = 40,
                   .falloff_scale = 100,
                   .brightness = -1,
                   .saturation = .5f } } }
};
}
