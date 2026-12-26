/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/sharpen.h"
#include "ops/sharpen/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
sharpen (device_chain &chain, const image_buffer &input,
         const sharpen_settings &p, const operation_context &context)
{
  const int radius = p.reach (context.frame);
  if (!radius)
    return input;
  const double sigma = p.radius * context.frame.scale;
  // exp(-128) already rounds to zero in float away from the center tap
  const float falloff = float (std::min (128., .5 / (sigma * sigma)));
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::sharpen, input, radius, falloff, p.amount,
                p.threshold, output);
  return output;
}
}
