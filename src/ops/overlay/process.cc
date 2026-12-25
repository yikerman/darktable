/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/overlay.h"
#include "ops/overlay/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
overlay (device_chain &chain, const image_buffer &input,
         const overlay_settings &, const operation_context &context)
{
  const auto &canvas = context.frame.bounds;
  return invoke_image (&chain, input.bounds (), input.format (), input.grid (),
                       kernels::overlay, input, *context.layer,
                       float (canvas.x), float (canvas.y), 0.f, 0.f, 1.f, 0.f,
                       1.f, 1.f, 1.f);
}
}
