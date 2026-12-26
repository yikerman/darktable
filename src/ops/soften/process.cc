/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/soften.h"
#include "ops/soften/filter.h"
#include "ops/soften/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
soften (device_chain &chain, const image_buffer &input,
        const soften_settings &p, const operation_context &context)
{
  const int radius
      = soften_blur (context.frame).radius (p.size, context.frame.scale);
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::soften, input, radius, std::exp2 (p.brightness),
                p.saturation / 100.f, p.amount / 100.f, output);
  return output;
}
}
