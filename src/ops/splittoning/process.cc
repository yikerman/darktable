/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/splittoning.h"
#include "ops/splittoning/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
splittoning (device_chain &chain, const image_buffer &input,
             const splittoning_settings &p, const operation_context &)
{
  // balance is the percentage toward highlights, so increasing it lowers the
  // pivot
  const float center = (100.f - p.balance) / 100.f;
  const float half_width = p.compress / 220.f;
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::splittoning, input, center - half_width,
                center + half_width, p.shadow_hue, p.shadow_saturation,
                p.highlight_hue, p.highlight_saturation, output);
  return output;
}
}
