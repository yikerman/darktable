/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/operations/crop/settings.h"
#include "develop/render/operation.h"
#include "kernels/copy_window.h"

namespace dt::ops
{
image_buffer crop(device_chain &chain, const image_buffer &input, const operation_context &context)
{
  const auto area = crop_settings::from(context.params).area(context.domain);
  auto out = chain.allocate(*context.output, input.format(), {input.grid().scale});
  chain.submit(kernels::copy_window, input, area.x, area.y, out);
  return out;
}
}
