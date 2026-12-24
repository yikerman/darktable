/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/operation.h"
#include "kernels/vibrance.h"

namespace dt::ops
{
image_buffer vibrance(device_chain &chain, const image_buffer &input, const operation_context &context)
{
  auto output = chain.allocate(input.bounds(), input.format(), input.grid());
  chain.submit(kernels::vibrance, input, context.params.get("amount") / 100.f, output);
  return output;
}
}
