/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lowpass/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/bilateral.h"

namespace dt::ops
{
static input_area
_needs (const lowpass_settings &params, const operation_frame &frame,
        output_area window)
{
  // a Deriche recurrence depends on both ends of every scan line
  if (params.algorithm == lowpass_filter::gaussian)
    return frame.bounds;
  return around (window, bilateral_grid (frame, params.radius, 100).reach (),
                 frame);
}

static operation_memory
_memory (const lowpass_settings &params, const operation_frame &frame)
{
  operation_memory s;
  if (params.algorithm == lowpass_filter::gaussian)
    {
      s.bytes_per_pixel = 4 * 4 * sizeof (float);
      s.fixed_bytes
          = 2 * 2 * 4 * sizeof (float)
            * std::size_t (std::max (frame.bounds.width, frame.bounds.height));
    }
  else
    s = bilateral_grid (frame, params.radius, 100).memory ();
  s.managed_bytes_per_pixel = 4 * sizeof (float);
  return s;
}

using s = lowpass_settings;
extern const operation_spec lowpass_spec = operation_definition<s>{
  .label = "lowpass",
  .model = color_model::lab,
  .fields = { { .key = "radius",
                .value = &s::radius,
                .label = "radius",
                .min = .1,
                .max = 500,
                .tooltip = "radius of gaussian/bilateral blur" },
              { .key = "algorithm",
                .value = &s::algorithm,
                .label = "soften with",
                .choices = { "gaussian", "bilateral filter" },
                .tooltip = "which filter to use for blurring" },
              { .key = "contrast",
                .value = &s::contrast,
                .label = "contrast",
                .min = -3,
                .max = 3,
                .tooltip = "contrast of lowpass filter" },
              { .key = "brightness",
                .value = &s::brightness,
                .label = "brightness",
                .min = -3,
                .max = 3,
                .tooltip = "brightness adjustment of lowpass filter" },
              { .key = "saturation",
                .value = &s::saturation,
                .label = "saturation",
                .min = -3,
                .max = 3,
                .tooltip = "color saturation of lowpass filter" },
              { .key = "unbound",
                .value = &s::unbound,
                .label = "unbounded",
                .hidden = true },
              { .key = "order",
                .value = &s::order,
                .label = "gaussian order",
                .choices = { "order 0", "order 1", "order 2" },
                .hidden = true } },
  .needs = _needs,
  .memory = _memory,
  .order = 33,
  .presets = { { "local contrast mask",
                 { .radius = 50, .contrast = -1, .saturation = 0 } } }
};
}
