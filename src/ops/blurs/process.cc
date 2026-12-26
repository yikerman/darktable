/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/blurs_convolve.h"
#include "ops/blurs/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
blurs (device_chain &chain, const image_buffer &input, const blurs_settings &p,
       const operation_context &context)
{
  const int radius = p.reach (context.frame.scale);
  // the offsets and weights of nine samples
  auto taps = std::make_shared<Halide::Runtime::Buffer<float>> (27);
  int i = 0;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x)
      {
        (*taps) (i++) = x * radius;
        (*taps) (i++) = y * radius;
        (*taps) (i++) = (x ? .25f : .5f) * (y ? .25f : .5f);
      }
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::blurs_convolve, input, taps);
}
}
