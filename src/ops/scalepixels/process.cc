/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/scalepixels.h"
#include "runtime/operation.h"
#include "runtime/spatial.h"
#include "settings.h"

namespace dt::ops
{
image_buffer
scalepixels (device_chain &chain, const image_buffer &input,
             const scalepixels_settings &p, const operation_context &context)
{
  if (p.pixel_aspect_ratio == 1)
    return window_of (chain, input, context.window);
  const pixel_aspect_grid grid (p, context.frame);
  return invoke_image (chain, context.window, input.format (), input.grid (),
                       kernels::scalepixels, input, grid.vertical, grid.first,
                       grid.extent, grid.output_first, grid.output_extent,
                       grid.direction, grid.source_step,
                       input.format ().role == channel_role::coverage);
}
}
