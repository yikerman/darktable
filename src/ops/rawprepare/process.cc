/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "kernels/rawprepare_mosaic.h"
#include "kernels/sensor_gains.h"
#include "ops/rawprepare/settings.h"
#include "runtime/mosaic.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
rawprepare (device_chain &chain, const image_buffer &input,
            const rawprepare_settings &p, const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  const auto levels = p.sensor_levels (facts);
  const auto &b = levels.black;
  const float w = levels.effective_white ();
  auto output
      = chain.allocate (context.window, input.format (), input.grid ());
  chain.submit (kernels::rawprepare_mosaic, input, 0, 0, 0, 0, b[0], b[1],
                b[2], b[3], w - b[0], w - b[1], w - b[2], w - b[3], output);
  const auto gains = sensor_gains (p, facts);
  if (gains == std::array{ 1.f, 1.f, 1.f, 1.f })
    return output;
  const mosaic_pattern sites (facts);
  const auto [d, e, f] = sites.words;
  return invoke_image (chain, context.window, output.format (), output.grid (),
                       kernels::sensor_gains, output, sites.filters, d, e, f,
                       gains[0], gains[1], gains[2], gains[3]);
}
}
