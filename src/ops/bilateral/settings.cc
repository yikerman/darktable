/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
static input_area
_needs (const bilateral_settings &params, const operation_frame &frame,
        output_area window)
{
  const bilateral_filter filter (params.radius, frame);
  return around (
      window, filter.direct () ? filter.radius : lattice_radius (filter.sigma),
      frame);
}

static operation_memory
_memory (const bilateral_settings &params, const operation_frame &frame)
{
  const bilateral_filter filter (params.radius, frame);
  return filter.direct () ? operation_memory{}
                          : lattice<5>::memory (frame.bounds, filter.sigma);
}

using s = bilateral_settings;
extern const operation_spec bilateral_spec = operation_definition<s>{
  .label = "surface blur",
  .model = color_model::rgb,
  .fields = { { .key = "radius",
                .value = &s::radius,
                .label = "radius",
                .min = 1,
                .max = 50,
                .tooltip = "spatial extent of the gaussian",
                .soft_max = 30 },
              { .key = "red",
                .value = &s::red,
                .label = "red",
                .min = .0001f,
                .step = .0001,
                .digits = 4,
                .tooltip = "how much to blur red",
                .soft_max = .1 },
              { .key = "green",
                .value = &s::green,
                .label = "green",
                .min = .0001f,
                .step = .0001,
                .digits = 4,
                .tooltip = "how much to blur green",
                .soft_max = .1 },
              { .key = "blue",
                .value = &s::blue,
                .label = "blue",
                .min = .0001f,
                .step = .0001,
                .digits = 4,
                .tooltip = "how much to blur blue",
                .soft_max = .1 } },
  .needs = _needs,
  .memory = _memory,
  .order = 10
};
}
