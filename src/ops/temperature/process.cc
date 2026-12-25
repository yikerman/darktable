/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/temperature.h"
#include "ops/temperature/settings.h"
#include "runtime/mosaic.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
temperature (device_chain &chain, const image_buffer &input,
             const temperature_settings &p, const operation_context &context)
{
  const mosaic_pattern sites (*context.frame.facts);
  const auto [a, b, c] = sites.words;
  return invoke_image (&chain, input.bounds (), input.format (), input.grid (),
                       kernels::temperature, input, sites.filters, a, b, c,
                       p.red, p.green, p.blue, p.various);
}
}
