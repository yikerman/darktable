/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/velvia.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
velvia (device_chain &chain, const image_buffer &input,
        const operation_context &context)
{
  const auto &p = context.params;
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::velvia, input, p.get ("strength") / 100.f,
                p.get ("bias"), output);
  return output;
}
}
