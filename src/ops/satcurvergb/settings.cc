/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/satcurvergb/settings.h"
#include "ir/curve.h"

namespace dt::ops
{
using s = satcurvergb_settings;

extern const operation_spec satcurvergb_spec = operation_definition<s>{
  .label = N_ ("saturation curve"),
  .model = color_model::rgb,
  .fields
  = { { .key = "saturation",
        .value = curve_member<s> (&s::saturation),
        .label = N_ ("saturation"),
        .hidden = true },
      { .key = "brilliance",
        .value = curve_member<s> (&s::brilliance),
        .label = N_ ("brilliance"),
        .hidden = true },
      { .key = "formula",
        .value = &s::formula,
        .label = N_ ("saturation formula"),
        .choices = { N_ ("JzAzBz"), N_ ("darktable UCS") },
        .tooltip = N_ ("choose the perceptual saturation definition used by "
                       "both curves") },
      { .key = "use_guided_filter",
        .value = &s::use_guided_filter,
        .label = N_ ("use guided filter"),
        .hidden = true },
      { .key = "gf_radius",
        .value = &s::gf_radius,
        .label = N_ ("filter radius"),
        .min = .5,
        .max = 200,
        .digits = 1,
        .tooltip = N_ ("size of the neighborhood used to guide the filter"),
        .suffix = N_ ("px") },
      { .key = "gf_feathering",
        .value = &s::gf_feathering,
        .label = N_ ("edge feathering"),
        .min = .1,
        .max = 50,
        .digits = 1,
        .tooltip = N_ (
            "higher values produce softer, less edge-sensitive transitions") },
      { .key = "gf_protect_center",
        .value = &s::gf_protect_center,
        .label = N_ ("protect near-neutrals"),
        .max = .5,
        .digits = 1,
        .display_scale = 100,
        .tooltip = N_ (
            "center of the saturation range protected from the guided filter"),
        .suffix = "%" },
      { .key = "gf_protect_width",
        .value = &s::gf_protect_width,
        .label = N_ ("protection transition width"),
        .max = .3,
        .digits = 0,
        .display_scale = 100,
        .tooltip
        = N_ ("width of the smooth transition around the protected center, "
              "wider values give a gentler, less abrupt protection falloff"),
        .suffix = "%" },
      { .key = "noise_protection",
        .value = &s::noise_protection,
        .label = N_ ("noise protection"),
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("limit curve changes in noisy or uncertain regions"),
        .suffix = "%" } },
  .needs =
      [] (const s &p, const operation_frame &frame, output_area window)
    {
      // two box means followed by the 3x3 confidence estimate
      const int r = p.radius ();
      if (!r)
        return next (window);
      const int span = 2 * r + 1;
      auto area = around (window, span, frame);
      // keep the summation order of box_columns. small changes of covariance
      // can cross the singularity threshold in the guided filter
      const int dx = (area.x - frame.bounds.x) % span,
                dy = (area.y - frame.bounds.y) % span;
      return input_area{ area.x - dx, area.y - dy, area.width + dx,
                         area.height + dy };
    },
  .memory =
      [] (const s &p, const operation_frame &)
    {
      // guide, model, residual and four transposed box filters (4+3+6+4)
      return operation_memory{
        .bytes_per_pixel = p.radius () ? (9 + 4 * 17) * sizeof (float) : 0,
        .fixed_bytes = 1024 * sizeof (float)
      };
    },
  .order = 41.7,
  .reading = reading_domain::complete_input,
  .presets = { { N_ ("neutral"), {} },
               { N_ ("gentle saturation"),
                 { .saturation = { { 0, .60 }, { 1, .55 } } } },
               { N_ ("protect saturated colors"),
                 { .saturation = { { 0, .5 }, { .45, .62 }, { 1, .42 } } } },
               { N_ ("gentle brilliance"),
                 { .brilliance = { { 0, .56 }, { 1, .54 } } } },
               { N_ ("bright mids, protect extremes"),
                 { .brilliance = { { 0, .5 }, { .4, .58 }, { 1, .48 } } } } },
  .view = parameters<satcurvergb_view> ({})
};
}
