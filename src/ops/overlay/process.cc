/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/overlay.h"
#include "kernels/resample.h"
#include "ops/overlay/settings.h"
#include "runtime/operation.h"

#include <cmath>
#include <numbers>

namespace dt::ops
{
image_buffer
overlay (device_chain &chain, const image_buffer &input,
         const overlay_settings &p, const operation_context &context)
{
  if (!context.layer || p.opacity == 0)
    return input;
  const auto &canvas = context.frame.bounds;
  auto marker = *context.layer;
  const auto rect = marker.bounds ();
  const auto place = p.placement (context.frame, rect);
  if (p.source != overlay_source::stage
      && (place.width < 3 || place.height < 3))
    return input;
  if (place.taps)
    {
      // the reference uses the rounded horizontal rate for both axes
      const float rate = float (place.width) / rect.width;
      const float offset = .5f - .5f / rate;
      marker = invoke_image (chain, { 0, 0, place.width, place.height },
                             marker.format (), {}, kernels::resample, marker,
                             rect.x, rect.y, offset, offset, rate, 3, 1,
                             place.taps);
    }
  const auto angle = p.rotation * std::numbers::pi / 180.;
  const float ca = std::cos (angle), sa = std::sin (angle);
  const float w = place.scale * rect.width, h = place.scale * rect.height;
  const float box_w = std::abs (ca * w) + std::abs (sa * h);
  const float box_h = std::abs (ca * h) + std::abs (sa * w);
  const float tx
      = canvas.x
        + (box_w - w + (p.alignment % 3) * (canvas.width - box_w)) * .5f
        + p.xoffset * place.xbase;
  const float ty
      = canvas.y
        + (box_h - h + (p.alignment / 3) * (canvas.height - box_h)) * .5f
        + p.yoffset * place.ybase;
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::overlay, input, marker, tx, ty, w * .5f,
                       h * .5f, ca, sa, marker.bounds ().width / w,
                       marker.bounds ().height / h, p.opacity / 100.f);
}
}
