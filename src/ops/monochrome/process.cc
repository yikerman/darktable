/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/monochrome.h"
#include "ops/monochrome/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
monochrome (device_chain &chain, const image_buffer &input,
            const monochrome_settings &p, const operation_context &context)
{
  const auto frame = context.frame.bounds;
  const auto area = input.bounds ();
  const auto g = monochrome_grid (context.frame);
  const auto dx = area.x - frame.x, dy = area.y - frame.y;
  const float sigma = p.size * 128.f;
  auto out = chain.allocate (area, input.format (), input.grid ());
  chain.submit (kernels::monochrome, input, p.a, p.b, 2.f * sigma * sigma,
                p.highlights, g.extent (dx, area.width),
                g.extent (dy, area.height), g.depth, g.sigma, g.spatial,
                g.range, g.gain (-1), dx, dy, out);
  return out;
}
}
