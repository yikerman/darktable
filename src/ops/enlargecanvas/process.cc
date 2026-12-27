/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/borders.h"
#include "ops/enlargecanvas/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
enlargecanvas (device_chain &chain, const image_buffer &input,
               const enlargecanvas_settings &p,
               const operation_context &context)
{
  const auto full = context.frame.bounds;
  const auto placement = p.geometry (context.frame)
                             .forward ({ double (full.x), double (full.y) });
  const int left = int (placement.x), top = int (placement.y);
  const bool white = p.color == canvas_color::white;
  const float r = white || p.color == canvas_color::red;
  const float g = white || p.color == canvas_color::green;
  const float b = white || p.color == canvas_color::blue;
  auto output
      = chain.allocate (context.window, input.format (), input.grid ());
  chain.submit (kernels::borders, input, left, top, full.width, full.height,
                full.x, full.y, 0, 0, left + full.width, top + full.height, r,
                g, b, r, g, b, output);
  return output;
}
}
