/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/hazeremoval/process.h"
#include "kernels/haze_analysis.h"
#include "kernels/haze_channels.h"
#include "kernels/hazeremoval.h"
#include "ops/hazeremoval/settings.h"
#include "runtime/operation.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
struct haze_windows
{
  int dark, guide;

  static haze_windows
  at (double scale)
  {
    const auto w = std::min (1., scale);
    return { 2 + int (std::ceil (4 * w)), 3 + int (std::ceil (6 * w)) };
  }
};

int
haze_application_reach (double scale)
{
  const auto [dark, guide] = haze_windows::at (scale);
  return 2 * (dark + guide);
}

image_buffer
estimate_haze (device_chain &chain, const image_buffer &input)
{
  const auto bounds = input.bounds ();
  const auto samples = chain.array<float> ({ 2, bounds.width, bounds.height });
  chain.submit (kernels::haze_channels, input,
                haze_windows::at (input.grid ().scale).dark, samples);
  return invoke_image (chain, { 0, 0, 1, 1 },
                       { color_model::rgb, channel_role::alpha }, {},
                       kernels::haze_analysis, input, samples);
}

image_buffer
apply_haze (device_chain &chain, const image_buffer &input,
            const image_buffer &atmosphere, const hazeremoval_settings &params)
{
  const auto [dark, guide] = haze_windows::at (input.grid ().scale);
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::hazeremoval, input, atmosphere, dark, guide,
                       params.strength, params.distance);
}

image_buffer
hazeremoval (device_chain &chain, const image_buffer &input,
             const hazeremoval_settings &params,
             const operation_context &context)
{
  if (params.strength == 0)
    return input;
  pre (input.bounds () == pixel_rect (context.frame.bounds));
  return apply_haze (chain, input, estimate_haze (chain, input), params);
}
}
