/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/highpass.h"
#include "ops/highpass/settings.h"
#include "runtime/box.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
highpass (device_chain &chain, const image_buffer &input,
          const highpass_settings &p, const operation_context &)
{
  const int radius = highpass_blur.radius (p.sharpness, input.grid ().scale);
  const float contrast = p.contrast / 100.f * 3.75f;
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::highpass, input, radius, contrast, output);
  return output;
}
}
