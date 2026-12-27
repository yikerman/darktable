/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/shadhi/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/bilateral.h"

namespace dt::ops
{
using s = shadhi_settings;

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  if (!p.adjusts_tones ())
    return around (window, 0, frame);
  // the Deriche recurrence depends on both ends of each scan line
  if (p.algorithm == shadhi_filter::gaussian)
    return frame.bounds;
  return around (window, bilateral_grid (frame, p.radius, 100).reach (),
                 frame);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  if (!p.adjusts_tones ())
    return {};
  operation_memory m;
  if (p.algorithm == shadhi_filter::gaussian)
    m = { 16 * sizeof (float),
          16 * sizeof (float)
              * std::size_t (
                  std::max (frame.bounds.width, frame.bounds.height)) };
  else
    m = bilateral_grid (frame, p.radius, 100).memory ();
  m.managed_bytes_per_pixel = 4 * sizeof (float);
  return m;
}

extern const operation_spec shadhi_spec = operation_definition<s>{
  .label = N_ ("shadows and highlights"),
  .model = color_model::lab,
  .fields = { { .key = "shadows",
                .value = &s::shadows,
                .label = N_ ("shadows"),
                .min = -100,
                .max = 100,
                .tooltip = N_ ("correct shadows") },
              { .key = "highlights",
                .value = &s::highlights,
                .label = N_ ("highlights"),
                .min = -100,
                .max = 100,
                .tooltip = N_ ("correct highlights") },
              { .key = "whitepoint",
                .value = &s::whitepoint,
                .label = N_ ("white point adjustment"),
                .min = -10,
                .max = 10,
                .tooltip = N_ ("shift white point") },
              { .key = "shadhi_algo",
                .value = &s::algorithm,
                .label = N_ ("soften with"),
                .choices = { N_ ("gaussian"), N_ ("bilateral filter") },
                .tooltip
                = N_ ("filter to use for softening. bilateral avoids halos") },
              { .key = "radius",
                .value = &s::radius,
                .label = N_ ("radius"),
                .min = .1,
                .max = 500,
                .tooltip = N_ ("spatial extent") },
              { .key = "compress",
                .value = &s::compress,
                .label = N_ ("compress"),
                .max = 100,
                .tooltip = N_ ("compress the effect on shadows/highlights "
                               "and\npreserve mid-tones"),
                .suffix = "%" },
              { .key = "shadows_ccorrect",
                .value = &s::shadows_ccorrect,
                .label = N_ ("shadows color adjustment"),
                .max = 100,
                .tooltip = N_ ("adjust saturation of shadows"),
                .suffix = "%" },
              { .key = "highlights_ccorrect",
                .value = &s::highlights_ccorrect,
                .label = N_ ("highlights color adjustment"),
                .max = 100,
                .tooltip = N_ ("adjust saturation of highlights"),
                .suffix = "%" } },
  .needs = _needs,
  .memory = _memory,
  .order = 50
};
}
