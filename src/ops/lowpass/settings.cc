/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/bilateral.h"

namespace dt::ops
{
static operation_support
_support (const operation_values &params, operation_grid grid)
{
  operation_support s;
  if (params.get<std::int32_t> ("algorithm") == 0)
    {
      // a Deriche recurrence depends on both ends of every scan line
      s.radius = -1;
      s.bytes_per_pixel = 4 * 4 * sizeof (float);
      s.fixed_bytes = 2 * 2 * 4 * sizeof (float)
                      * std::size_t (std::max (grid.width, grid.height));
    }
  else
    s = bilateral_grid (grid, params.get ("radius"), 100).support ();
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
  .support = _support,
  .presets
  = { { "local contrast mask",
        { { "radius", 50.f }, { "contrast", -1.f }, { "saturation", 0.f } } } }
};
}
