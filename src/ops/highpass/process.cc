/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/highpass.h"
#include "runtime/box.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
highpass (device_chain &chain, const image_buffer &input,
          const operation_context &context)
{
  const auto &params = context.params;
  const int radius
      = highpass_blur.radius (params.get ("sharpness"), input.grid ().scale);
  const float contrast = params.get ("contrast") / 100.f * 3.75f;
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::highpass, input, radius, contrast, output);
  return output;
}
}
