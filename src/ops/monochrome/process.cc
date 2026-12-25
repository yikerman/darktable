/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/monochrome.h"
#include "runtime/operation.h"
#include "settings.h"

namespace dt::ops
{
image_buffer
monochrome (device_chain &chain, const image_buffer &input,
            const operation_context &context)
{
  const auto &p = context.params;
  const auto frame = context.domain, area = input.bounds ();
  const auto g
      = monochrome_grid ({ frame.width, frame.height, input.grid ().scale });
  const auto dx = area.x - frame.x, dy = area.y - frame.y;
  const float sigma = p.get ("size") * 128.f;
  auto out = chain.allocate (area, input.format (), input.grid ());
  chain.submit (kernels::monochrome, input, p.get ("a"), p.get ("b"),
                2.f * sigma * sigma, p.get ("highlights"),
                g.extent (dx, area.width), g.extent (dy, area.height), g.depth,
                g.sigma, g.spatial, g.range, g.gain (-1), dx, dy, out);
  return out;
}
}
