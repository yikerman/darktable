/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/watermark/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = watermark_settings;

extern const operation_spec watermark_spec = operation_definition<s>{
  .label = N_ ("watermark"),
  .model = color_model::rgb,
  .fields
  = { { .key = "filename",
        .value = &s::filename,
        .label = N_ ("marker"),
        .hidden = true },
      { .key = "artwork",
        .value = &s::artwork,
        .label = N_ ("marker data"),
        .hidden = true },
      { .key = "text",
        .value = &s::text,
        .label = N_ ("text"),
        .hidden = true },
      { .key = "font",
        .value = &s::font,
        .label = N_ ("font"),
        .hidden = true },
      { .key = "color",
        .value = &s::color,
        .label = N_ ("color"),
        .hidden = true },
      { .key = "opacity",
        .value = &s::opacity,
        .label = N_ ("opacity"),
        .max = 100,
        .tooltip = N_ ("the opacity of the watermark"),
        .suffix = "%" },
      { .key = "rotate",
        .value = &s::rotate,
        .label = N_ ("rotation"),
        .min = -180,
        .max = 180,
        .display_scale = -1,
        .tooltip = N_ ("the rotation of the watermark"),
        .suffix = "°" },
      { .key = "scale",
        .value = &s::scale,
        .label = N_ ("scale"),
        .min = 1,
        .max = 500,
        .tooltip = N_ ("the scale of the watermark"),
        .soft_max = 100,
        .suffix = "%" },
      { .key = "scale_base",
        .value = &s::scale_base,
        .label = N_ ("scale on"),
        .choices = { N_ ("image"), N_ ("larger border"), N_ ("smaller border"),
                     N_ ("height"), N_ ("advanced options") },
        .tooltip
        = N_ ("choose how to scale the watermark\n"
              "• image: scale watermark relative to whole image\n"
              "• larger border: scale larger watermark border relative "
              "to larger image border\n"
              "• smaller border: scale larger watermark border "
              "relative to smaller image border\n"
              "• height: scale watermark height to image height\n"
              "• advanced options: choose watermark and image "
              "dimensions independently") },
      { .key = "scale_img",
        .value = &s::scale_img,
        .label = N_ ("scale marker to"),
        .choices = { N_ ("image width"), N_ ("image height"),
                     N_ ("larger image border"), N_ ("smaller image border") },
        .tooltip = N_ ("reference image dimension against which to scale the "
                       "watermark") },
      { .key = "scale_svg",
        .value = &s::scale_svg,
        .label = N_ ("scale marker reference"),
        .choices = { N_ ("marker width"), N_ ("marker height") },
        .tooltip = N_ ("watermark dimension to scale") },
      { .key = "alignment",
        .value = &s::alignment,
        .label = N_ ("alignment"),
        .max = 8,
        .hidden = true },
      { "xoffset", &s::xoffset, N_ ("x offset"), -1, 1, .001, 3 },
      { "yoffset", &s::yoffset, N_ ("y offset"), -1, 1, .001, 3 } },
  .valid = [] (const s &p)
    { return !p.filename.contains ('/') && !p.filename.contains ('\\'); },
  .output_effect = true,
  .uses_variables = true,
  .order = 77,
  .couple =
      [] (operation_values &values, const operation_fields &changes)
    {
      if (changes.contains ("filename") && !changes.contains ("artwork"))
        values.fields.at ("artwork") = std::optional<asset_id>{};
    }
};
}
