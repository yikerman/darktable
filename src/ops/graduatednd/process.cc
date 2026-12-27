/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/graduatednd.h"
#include "ops/graduatednd/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
graduatednd (device_chain &chain, const image_buffer &input,
             const graduatednd_settings &p, const operation_context &context)
{
  if (p.density == 0)
    return input;
  const auto [x, y, width, height] = context.frame.bounds;
  const auto n = p.normal ();
  const double slope
      = height / (std::hypot (width, height) * (1 - .009 * p.hardness));
  const double dx = -2 * n.x * slope / width;
  const double dy = -2 * n.y * slope / height;
  // coarse samples must share the full-resolution filter's center convention
  const double phase = (1 - context.frame.scale) / 2;
  const double offset
      = (2 * p.level () + n.x + n.y) * slope + phase * (dx + dy);
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::graduatednd, input, p.density, float (offset),
                       float (dx), float (dy), x, y, p.hue, p.saturation);
}
}
