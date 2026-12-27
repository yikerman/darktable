/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
static input_area
_needs (const defringe_settings &, const operation_frame &frame, output_area)
{
  // both Deriche scans and the average modes depend on the complete frame
  return frame.bounds;
}

static operation_memory
_memory (const defringe_settings &, const operation_frame &frame)
{
  return {
    .bytes_per_pixel = 8 * sizeof (float),
    .fixed_bytes
    = 10 * sizeof (float)
          * std::size_t (std::max (frame.bounds.width, frame.bounds.height))
      + 2 * 233 * sizeof (int),
    .managed_bytes_per_pixel = 4 * sizeof (float),
  };
}

using s = defringe_settings;
extern const operation_spec defringe_spec = operation_definition<s>{
  .label = N_ ("defringe"),
  .model = color_model::lab,
  .fields = {
    { .key = "op_mode",
      .value = &s::op_mode,
      .label = N_ ("operation mode"),
      .choices = { N_ ("global average (fast)"), N_ ("local average (slow)"),
                   N_ ("static threshold (fast)") },
      .tooltip = N_ ("method for color protection:\n"
                     " - global average: fast, might show slightly wrong previews in high "
                     "magnification; might sometimes protect saturation too much or too low in comparison to local "
                     "average\n - local average: slower, might protect saturation better than global average by using "
                     "near pixels as color reference, so it can still allow for more desaturation where required\n - "
                     "static: fast, only uses the threshold as a static limit") },
    { .key = "radius",
      .value = &s::radius,
      .label = N_ ("edge detection radius"),
      .min = .5,
      .max = 20,
      .tooltip = N_ ("radius for detecting fringe") },
    { .key = "thresh",
      .value = &s::thresh,
      .label = N_ ("threshold"),
      .min = .5,
      .max = 128,
      .tooltip = N_ ("threshold for defringe, higher values mean less defringing") },
  },
  .needs = _needs,
  .memory = _memory,
  .order = 31,
};
}
