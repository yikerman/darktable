/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/bilat/settings.h"
#include "ir/operation_definition.hpp"
#include "ops/bilat/pyramid.h"

namespace dt::ops
{
namespace
{
using s = bilat_settings;

bool
_valid (const s &p)
{
  return p.mode == bilat_mode::grid ? p.sigma_s >= 3 && p.sigma_r >= 1
                                    : p.sigma_s <= 2 && p.sigma_r <= 2;
}

input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  if (p.mode == bilat_mode::laplacian)
    return laplacian_pyramid{ frame.bounds }.levels () ? frame.bounds
                                                       : next (window);
  return around (window,
                 local_contrast_grid (frame, p.sigma_s, p.sigma_r).reach (),
                 frame);
}

operation_memory
_memory (const s &p, const operation_frame &frame)
{
  if (p.mode == bilat_mode::grid)
    return local_contrast_grid (frame, p.sigma_s, p.sigma_r).memory ();
  const laplacian_pyramid pyramid{ frame.bounds };
  const int last = pyramid.levels ();
  std::size_t cells = 0;
  const auto size
      = [] (pixel_rect r) { return std::size_t (r.width) * r.height; };
  for (int l = 1; l <= last; ++l)
    {
      cells += pyramid_channels * size (pyramid.gaussian (l));
      if (l != last)
        cells += size (pyramid.reconstruction (l));
    }
  const auto pixels = size (pyramid.image);
  return { .managed_bytes_per_pixel
           = (cells * sizeof (float) + pixels - 1) / pixels };
}
}

extern const operation_spec bilat_spec = operation_definition<s>{
  .label = N_ ("local contrast"),
  .model = color_model::lab,
  .fields
  = { { .key = "mode",
        .value = &s::mode,
        .label = N_ ("mode"),
        .choices = { N_ ("bilateral grid"), N_ ("local laplacian filter") },
        .tooltip = N_ ("bilateral is faster but can produce edge artifacts at "
                       "extreme settings") },
      { .key = "detail",
        .value = &s::detail,
        .label = N_ ("detail"),
        .max = 5,
        .step = .01,
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("changes the local contrast"),
        .suffix = "%" },
      { .key = "sigma_s",
        .value = &s::sigma_s,
        .label = N_ ("shadows or coarseness"),
        .max = 100 },
      { .key = "sigma_r",
        .value = &s::sigma_r,
        .label = N_ ("highlights or contrast"),
        .max = 100 },
      { .key = "midtone",
        .value = &s::midtone,
        .label = N_ ("midtone range"),
        .min = .001,
        .step = .001,
        .digits = 3,
        .tooltip = N_ ("lower values compress dynamic range, higher values "
                       "strengthen local contrast") } },
  .needs = _needs,
  .memory = _memory,
  .valid = _valid,
  .order = 54,
  .presets
  = { { N_ ("clarity"), { .detail = 1.33f, .sigma_s = 0, .sigma_r = 0 } },
      { N_ ("HDR local tone-mapping"),
        { .detail = 2, .sigma_s = 0, .sigma_r = 0, .midtone = .25f } } }
};
}
