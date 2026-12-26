/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/reorient.h"
#include "ops/flip/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
flip (device_chain &chain, const image_buffer &input,
      const flip_settings &settings, const operation_context &context)
{
  const auto map = settings.mapping (context.frame);
  const auto first
      = map.reverse ({ double (context.window.x), double (context.window.y) });
  return invoke_image (chain, context.window, input.format (), input.grid (),
                       kernels::reorient, input, map.transpose,
                       int (first.x) - input.bounds ().x,
                       int (first.y) - input.bounds ().y, map.dx, map.dy);
}
}
