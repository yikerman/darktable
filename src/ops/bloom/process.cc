/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/bloom.h"
#include "ops/bloom/settings.h"
#include "runtime/box.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
bloom (device_chain &chain, const image_buffer &input, const bloom_settings &p,
       const operation_context &)
{
  const int radius = bloom_blur.radius (p.size, input.grid ().scale);
  const float gain = 1.f / std::exp2 (-float (box_fraction (p.strength)));
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::bloom, input, radius, gain, p.threshold, output);
  return output;
}
}
