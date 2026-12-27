/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorbalance.h"
#include "ops/colorbalance/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
colorbalance (device_chain &chain, const image_buffer &input,
              const colorbalance_settings &p, const operation_context &)
{
  const auto &lift = p.lift;
  const auto &gamma = p.gamma;
  const auto &gain = p.gain;
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::colorbalance, input, int (p.mode), lift[0], lift[1],
                lift[2], lift[3], gamma[0], gamma[1], gamma[2], gamma[3],
                gain[0], gain[1], gain[2], gain[3], p.saturation,
                p.saturation_out, p.contrast, p.grey, output);
  return output;
}
}
