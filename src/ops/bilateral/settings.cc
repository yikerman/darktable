/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"

namespace dt::ops
{
static input_area
_needs (const operation_values &params, const operation_frame &frame,
        output_area window)
{
  const bilateral_filter filter (params.get ("radius"), frame);
  return around (
      window, filter.direct () ? filter.radius : lattice_radius (filter.sigma),
      frame);
}

static operation_memory
_memory (const operation_values &params, const operation_frame &frame)
{
  const bilateral_filter filter (params.get ("radius"), frame);
  return filter.direct () ? operation_memory{}
                          : lattice<5>::memory (frame.bounds, filter.sigma);
}

extern const operation_spec bilateral_spec{
  "bilateral",
  "surface blur",
  color_model::rgb,
  { { .key = "radius",
      .label = "radius",
      .initial = 15.f,
      .min = 1,
      .max = 50,
      .tooltip = "spatial extent of the gaussian",
      .soft_max = 30 },
    { .key = "red",
      .label = "red",
      .initial = .005f,
      .min = .0001f,
      .step = .0001,
      .digits = 4,
      .tooltip = "how much to blur red",
      .soft_max = .1 },
    { .key = "green",
      .label = "green",
      .initial = .005f,
      .min = .0001f,
      .step = .0001,
      .digits = 4,
      .tooltip = "how much to blur green",
      .soft_max = .1 },
    { .key = "blue",
      .label = "blue",
      .initial = .005f,
      .min = .0001f,
      .step = .0001,
      .digits = 4,
      .tooltip = "how much to blur blue",
      .soft_max = .1 } },
  _needs,
  _memory
};
}
