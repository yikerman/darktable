/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/dither/settings.h"
#include "ir/operation_definition.hpp"
#include "ir/request.h"

namespace dt::ops
{
using s = dither_settings;

bool
automatic_diffusion (const render_options &options)
{
  return options.purpose == render_purpose::export_file
         && options.format.model == color_model::rgb
         && !floating_point (options.depth);
}

static bool
_scan (const s &p, const operation_frame &frame)
{
  return frame.bounds.width >= 3 && frame.bounds.height >= 3
         && (explicit_diffusion (p.method)
             || (p.method == dither_method::automatic && frame.render
                 && automatic_diffusion (*frame.render)));
}

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  return _scan (p, frame) ? frame.bounds : next (window);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  if (!_scan (p, frame))
    return {};
  const auto width = std::size_t (frame.bounds.width);
  const auto height = std::size_t (frame.bounds.height);
  constexpr auto residual = 3 * sizeof (float);
  return { .bytes_per_pixel = residual,
           .fixed_bytes = residual * (width + 2 * height + 2) };
}

extern const operation_spec dither_spec = operation_definition<s>{
  .label = N_ ("dither or posterize"),
  .model = color_model::rgb,
  .fields = { { .key = "damping",
                .value = &s::damping,
                .label = N_ ("damping"),
                .min = -200,
                .max = 0,
                .digits = 3,
                .tooltip = N_ ("damping level of random dither"),
                .suffix = " dB" },
              { .key = "method",
                .value = &s::method,
                .label = N_ ("method"),
                .choices = { N_ ("random"), N_ ("Floyd-Steinberg 1-bit B&W"),
                             N_ ("Floyd-Steinberg 1-bit RGB"),
                             N_ ("Floyd-Steinberg 2-bit gray"),
                             N_ ("Floyd-Steinberg 2-bit RGB"),
                             N_ ("Floyd-Steinberg 4-bit gray"),
                             N_ ("Floyd-Steinberg 4-bit RGB"),
                             N_ ("Floyd-Steinberg 6-bit gray"),
                             N_ ("Floyd-Steinberg 8-bit RGB"),
                             N_ ("Floyd-Steinberg 16-bit RGB"),
                             N_ ("Floyd-Steinberg auto"),
                             N_ ("posterize 2 levels per channel"),
                             N_ ("posterize 3 levels per channel"),
                             N_ ("posterize 4 levels per channel"),
                             N_ ("posterize 5 levels per channel"),
                             N_ ("posterize 6 levels per channel"),
                             N_ ("posterize 7 levels per channel"),
                             N_ ("posterize 8 levels per channel") } } },
  .needs = _needs,
  .memory = _memory,
  .output_effect = true,
  .order = 75,
  .presets = { { N_ ("dither"), { dither_method::automatic, -200 } } }
};
}
