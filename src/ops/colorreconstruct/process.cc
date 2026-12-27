/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorreconstruct.h"
#include "ops/colorreconstruct/grid.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
colorreconstruct (device_chain &chain, const image_buffer &input,
                  const colorreconstruct_settings &p,
                  const operation_context &context)
{
  const auto area = input.bounds ();
  const auto frame = context.frame.bounds;
  const reconstruction_grid grid (p, context.frame);
  const auto dx = area.x - frame.x, dy = area.y - frame.y;
  const auto x = grid.nodes (dx, area.width, grid.columns);
  const auto y = grid.nodes (dy, area.height, grid.rows);
  auto output = chain.allocate (area, input.format (), input.grid ());
  chain.submit (kernels::colorreconstruct, input, dx, dy, x.first, y.first,
                x.size, y.size, grid.depth, grid.spatial, grid.range,
                p.threshold, int (p.precedence), p.hue, output);
  return output;
}
}
