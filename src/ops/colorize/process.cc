/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorize.h"
#include "runtime/operation.h"
#include "runtime/point.h"

namespace dt::ops
{
image_buffer
colorize (device_chain &chain, const image_buffer &input,
          const operation_context &context)
{
  const auto &p = context.params;
  const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).to_xyz;
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::colorize, input, p.get ("hue"), p.get ("saturation"),
                p.get ("lightness") / 100.f, p.get ("source_mix") / 100.f,
                m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], output);
  return output;
}
}
