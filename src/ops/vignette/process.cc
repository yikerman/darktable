/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/vignette.h"
#include "ops/vignette/geometry.h"
#include "runtime/operation.h"

#include <array>

namespace dt::ops
{
image_buffer
vignette (device_chain &chain, const image_buffer &input,
          const vignette_settings &p, const operation_context &context)
{
  const auto [x, y, width, height] = context.frame.bounds;
  const auto center = vignette_center (context.frame.bounds, p);
  const auto axes = vignette_axes (context.frame.bounds, p);
  // exact endpoint ratios bypass the effect in vignette.c:739-749,794-802
  if (axes.x == 0 || axes.y == 0)
    return input;
  const float shape = std::max (p.shape, .001f);
  const float falloff
      = std::max (p.falloff_scale / 100.f,
                  float (context.frame.scale / std::min (width, height)));
  // preserve the reference at full size while sampling the same field
  // at the center of a reduced grid (core/buffer.h)
  const double phase = .5 * (1 - context.frame.scale);
  constexpr std::array dither{ 0.f, 0x1p-8f, 0x1p-16f };
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::vignette, input, x, y, float (axes.x), float (axes.y),
                float (center.x - phase), float (center.y - phase),
                2.f / shape, shape / 2, p.scale / 100, falloff, p.brightness,
                p.saturation, dither[std::size_t (p.dithering)],
                int (p.unbound), output);
  return output;
}
}
