/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/atrous.h"
#include "ops/atrous/settings.h"
#include "runtime/operation.h"

#include <cmath>

namespace dt::ops
{
image_buffer
atrous (device_chain &chain, const image_buffer &input,
        const atrous_settings &settings, const operation_context &context)
{
  const auto p = settings.mixed ();
  const auto gain = [] (float value) { return 4 * value * value; };
  auto layer = input, result = input;
  int step = 1;
  if (context.reading)
    context.reading->emplace (
        operation_frame{ context.frame.bounds, context.frame.scale });
  for (float t : atrous_scales (context.frame))
    {
      const float noise = 10 * std::exp2 (-7 * (1 - t));
      auto coarse
          = chain.allocate (input.bounds (), input.format (), input.grid ());
      auto output
          = chain.allocate (input.bounds (), input.format (), input.grid ());
      chain.submit<2> (kernels::atrous, layer, result, step,
                       .0025f * p.edges (t), noise * p.luma_noise (t),
                       2 * noise * p.chroma_noise (t), gain (p.luma (t)),
                       gain (p.chroma (t)), coarse, output);
      layer = std::move (coarse);
      result = std::move (output);
      step *= 2;
    }
  return result;
}
}
