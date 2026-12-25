/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/rawprepare_mosaic.h"
#include "ops/rawprepare/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
rawprepare (device_chain &chain, const image_buffer &input,
            const rawprepare_settings &, const operation_context &context)
{
  const auto &b = context.frame.facts->black;
  const float w = context.frame.facts->white;
  auto output = chain.allocate (context.window, input.format ());
  chain.submit (kernels::rawprepare_mosaic, input, 0, 0, 0, 0, b[0], b[1],
                b[2], b[3], w - b[0], w - b[1], w - b[2], w - b[3], output);
  return output;
}
}
