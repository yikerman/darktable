/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/operation.h"
#include "kernels/colisa.h"

namespace dt::ops
{
image_buffer colisa(device_chain &chain, const image_buffer &input, const operation_context &context)
{
  const auto &p = context.params;
  auto output = chain.allocate(input.bounds(), input.format(), input.grid());
  chain.submit(kernels::colisa, input, p.get("contrast"), p.get("brightness"), p.get("saturation"), output);
  return output;
}
}
