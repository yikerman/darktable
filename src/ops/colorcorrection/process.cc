/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorcorrection.h"
#include "ops/colorcorrection/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
colorcorrection (device_chain &chain, const image_buffer &input,
                 const colorcorrection_settings &p, const operation_context &)
{
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::colorcorrection, input, (p.hia - p.loa) / 100.f,
                p.loa, (p.hib - p.lob) / 100.f, p.lob, p.saturation, output);
  return output;
}
}
