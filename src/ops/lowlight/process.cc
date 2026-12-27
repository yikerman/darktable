/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/lowlight.h"
#include "runtime/operation.h"
#include "settings.h"

namespace dt::ops
{
image_buffer
lowlight (device_chain &chain, const image_buffer &input,
          const lowlight_settings &p, const operation_context &)
{
  const lowlight_curve curve (p);
  const auto lut
      = std::make_shared<Halide::Runtime::Buffer<float>> (lowlight_samples);
  for (int i = 0; i < lowlight_samples; ++i)
    (*lut) (i) = curve.sample (i, lowlight_samples);
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::lowlight, input, lut, p.blueness);
}
}
