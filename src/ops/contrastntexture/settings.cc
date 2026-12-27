/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/contrastntexture/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = contrastntexture_settings;

static input_area
_needs (const s &, const operation_frame &frame, output_area)
{
  // the moment extrema and both directions of each recursive scan are global
  return frame.bounds;
}

static operation_memory
_memory (const s &, const operation_frame &frame)
{
  const auto side
      = std::size_t (std::max (frame.bounds.width, frame.bounds.height));
  // two moments, two scan directions, the transposed sums and column extrema
  return { .bytes_per_pixel = 8 * sizeof (float),
           .fixed_bytes = (10 * side + 2) * sizeof (float),
           .managed_bytes_per_pixel = 4 * sizeof (float) };
}

extern const operation_spec contrastntexture_spec = operation_definition<s>{
  .label = N_ ("contrast & texture"),
  .model = color_model::rgb,
  .fields
  = { { .key = "base_detail_level",
        .value = &s::base_detail_level,
        .label = N_ ("base detail level"),
        .min = 1,
        .max = 15,
        .tooltip = N_ ("adjust the detail level used for highlights, shadows, "
                       "and coarse details.\n"
                       "higher = more contrast boost in finer details\n"
                       "lower = more contrast boost in coarser details\n"
                       "press the mask button to preview the low pass filter "
                       "result used for shadows/highlights") },
      { .key = "gain_coarse",
        .value = &s::gain_coarse,
        .label = N_ ("coarse details"),
        .min = -1,
        .max = 5,
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("adjust coarse, low frequency content.\npress the mask "
                       "button to preview the effect"),
        .soft_max = 1.5,
        .suffix = "%" },
      { .key = "gain_medium",
        .value = &s::gain_medium,
        .label = N_ ("medium details"),
        .min = -1,
        .max = 5,
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("adjust medium, frequency content between coarse and "
                       "fine.\npress the mask button to preview the effect"),
        .soft_max = 1.5,
        .suffix = "%" },
      { .key = "gain_fine",
        .value = &s::gain_fine,
        .label = N_ ("fine details"),
        .min = -1,
        .max = 5,
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("adjust fine, high frequency content.\npress the mask "
                       "button to preview the effect"),
        .soft_max = 1.5,
        .suffix = "%" },
      { .key = "gain_highlights",
        .value = &s::gain_highlights,
        .label = N_ ("highlights"),
        .min = -5,
        .max = 5,
        .tooltip = N_ ("adjust highlights at the base detail level size"),
        .soft_min = -2,
        .soft_max = 2 },
      { .key = "gain_shadows",
        .value = &s::gain_shadows,
        .label = N_ ("shadows"),
        .min = -5,
        .max = 5,
        .tooltip = N_ ("adjust shadows at the base detail level size"),
        .soft_min = -2,
        .soft_max = 2 },
      { .key = "halo_control",
        .value = &s::halo_control,
        .label = N_ ("halo control"),
        .min = -10,
        .max = 10,
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ (
            "adjust the halo control of the filter.\n"
            "higher = suppress halos at the expense of details around edges.\n"
            "lower = allow more halos to get more local contrast and details"),
        .soft_min = -5,
        .soft_max = 5,
        .suffix = "%" },
      { .key = "noise_bias",
        .value = &s::noise_bias,
        .label = N_ ("noise bias"),
        .step = .0001,
        .digits = 4,
        .tooltip = N_ ("add bias to reduce shadow noise amplification.\nonly "
                       "affects dark parts of the image"),
        .soft_max = .2 } },
  .needs = _needs,
  .memory = _memory,
  .order = 28.51,
  .view = parameters<contrastntexture_view> (
      { { .key = "band",
          .value = &contrastntexture_view::band,
          .label = N_ ("preview"),
          .choices = { N_ ("coarse details"), N_ ("medium details"),
                       N_ ("fine details"), N_ ("base detail level") } } })
};
}
