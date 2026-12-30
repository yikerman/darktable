/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/hotpixels/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"
#include "ir/request.h"

namespace dt::ops
{
static input_area
_needs (const hotpixels_settings &p, const operation_frame &frame,
        output_area window)
{
  if (p.strength == 0)
    return next (window);
  const int radius
      = frame.monochrome || frame.facts->kind () == input_kind::monochrome ? 1
                                                                           : 2;
  auto region = around (window, radius, frame);
  if (p.markfixed)
    {
      const auto wide = grown (region, hotpixels_mark_reach, frame.bounds);
      region.x = wide.x;
      region.width = wide.width;
    }
  return region;
}

static operation_memory
_memory (const hotpixels_settings &p, const operation_frame &)
{
  if (p.strength == 0)
    return {};
  return { .bytes_per_pixel = p.preview_variant () ? sizeof (float) : 0,
           .fixed_bytes = 6 * 6 * 4 * 2 * sizeof (int) };
}

using s = hotpixels_settings;
extern const operation_spec hotpixels_spec = operation_definition<s>{
  .label = N_ ("hot pixels"),
  .model = color_model::none,
  .fields = { { .key = "threshold",
                .value = &s::threshold,
                .label = N_ ("threshold"),
                .digits = 4,
                .tooltip = N_ ("lower threshold for hot pixel") },
              { .key = "strength",
                .value = &s::strength,
                .label = N_ ("strength"),
                .digits = 4,
                .tooltip = N_ ("strength of hot pixel correction") },
              { .key = "permissive",
                .value = &s::permissive,
                .label = N_ ("detect by 3 neighbors"),
                .hidden = true },
              { .key = "markfixed",
                .value = &s::markfixed,
                .label = N_ ("mark fixed pixels"),
                .hidden = true } },
  .needs = _needs,
  .memory = _memory,
  .reads = picture::mosaic,
  .gives = picture::mosaic,
  .sensor_blend = true,
  .order = 6,
  .reading = reading_domain::complete_input,
  .instances = instance_policy::single,
  .purpose_variant = [] (const s &p, render_purpose purpose)
    { return purpose == render_purpose::preview && p.preview_variant (); }
};
}
