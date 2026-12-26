/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorcontrast.h"
#include "ops/colorcontrast/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
colorcontrast (device_chain &chain, const image_buffer &input,
               const colorcontrast_settings &p, const operation_context &)
{
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::colorcontrast, input, p.a_steepness, p.b_steepness,
                output);
  return output;
}
}
