/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/bilateral.h"

namespace dt::ops
{
static input_area
_needs (const operation_values &params, const operation_frame &frame,
        output_area window)
{
  // a Deriche recurrence depends on both ends of every scan line
  if (params.get<std::int32_t> ("algorithm") == 0)
    return frame.bounds;
  return around (window,
                 bilateral_grid (frame, params.get ("radius"), 100).reach (),
                 frame);
}

static operation_memory
_memory (const operation_values &params, const operation_frame &frame)
{
  operation_memory s;
  if (params.get<std::int32_t> ("algorithm") == 0)
    {
      s.bytes_per_pixel = 4 * 4 * sizeof (float);
      s.fixed_bytes
          = 2 * 2 * 4 * sizeof (float)
            * std::size_t (std::max (frame.bounds.width, frame.bounds.height));
    }
  else
    s = bilateral_grid (frame, params.get ("radius"), 100).memory ();
  s.managed_bytes_per_pixel = 4 * sizeof (float);
  return s;
}

extern const operation_spec lowpass_spec{
  .name = "lowpass",
  .label = "lowpass",
  .model = color_model::lab,
  .fields = { { .key = "radius",
                .label = "radius",
                .initial = 10.f,
                .min = .1,
                .max = 500,
                .step = .1,
                .tooltip = "radius of gaussian/bilateral blur" },
              { .key = "algorithm",
                .label = "soften with",
                .initial = 0,
                .step = 1,
                .choices = { "gaussian", "bilateral filter" },
                .tooltip = "which filter to use for blurring" },
              { .key = "contrast",
                .label = "contrast",
                .initial = 1.f,
                .min = -3,
                .max = 3,
                .tooltip = "contrast of lowpass filter" },
              { .key = "brightness",
                .label = "brightness",
                .initial = 0.f,
                .min = -3,
                .max = 3,
                .tooltip = "brightness adjustment of lowpass filter" },
              { .key = "saturation",
                .label = "saturation",
                .initial = 1.f,
                .min = -3,
                .max = 3,
                .tooltip = "color saturation of lowpass filter" },
              { .key = "unbound", .label = "unbounded", .initial = true },
              { .key = "order",
                .label = "gaussian order",
                .initial = 0,
                .max = 2,
                .step = 1,
                .choices = { "order 0", "order 1", "order 2" } } },
  .needs = _needs,
  .memory = _memory,
  .presets
  = { { "local contrast mask",
        { { "radius", 50.f }, { "contrast", -1.f }, { "saturation", 0.f } } } }
};
}
