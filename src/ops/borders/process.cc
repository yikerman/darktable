/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/borders.h"
#include "ops/borders/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
borders (device_chain &chain, const image_buffer &input,
         const borders_settings &p, const operation_context &context)
{
  const auto [canvas, image] = p.layout (
      context.frame.bounds, context.frame.scale, context.frame.native);
  const int right = image.x + image.width, bottom = image.y + image.height;
  const int margin_x = std::min (image.x, canvas.width - right);
  const int margin_y = std::min (image.y, canvas.height - bottom);
  const int margin = std::min (margin_x, margin_y);
  const int thickness = int (std::round (margin * double (p.frame_size)));
  const int gap = thickness == 0
                      ? 0
                      : int (std::round ((margin - thickness)
                                         * double (p.frame_offset)));
  const int outer = gap + thickness;
  // a fully offset line reaches the edge despite a one-sample margin imbalance
  const bool flush = thickness != 0 && p.frame_offset == 1.f;
  const auto [r, g, b] = p.color;
  const auto [fr, fg, fb] = p.frame_color;
  auto output
      = chain.allocate (context.window, input.format (), input.grid ());
  chain.submit (
      kernels::borders, input, image.x, image.y, image.width, image.height,
      context.frame.bounds.x, context.frame.bounds.y, gap, outer,
      flush && margin_x - margin < 2 ? canvas.width : right + outer,
      flush && margin_y - margin < 2 ? canvas.height : bottom + outer, r, g, b,
      fr, fg, fb, output);
  return output;
}
}
