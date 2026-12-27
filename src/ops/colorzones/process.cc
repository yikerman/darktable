/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorzones.h"
#include "kernels/colorzones_display.h"
#include "runtime/operation.h"
#include "settings.h"

namespace dt::ops
{
image_buffer
colorzones (device_chain &chain, const image_buffer &input,
            const colorzones_settings &p, const operation_context &context)
{
  const auto table = [&] (int i)
    {
      constexpr int size = 65536;
      auto lut = std::make_shared<Halide::Runtime::Buffer<float>> (size);
      p.sample (i, { lut->data (), size }, 1 + p.strength / 100.f);
      return lut;
    };
  if (context.view)
    return invoke_image (
        chain, input.bounds (), input.format (), input.grid (),
        kernels::colorzones_display, input,
        table (int (context.view->as<colorzones_view> ().axis)),
        int (p.channel));
  if (p == colorzones_settings{})
    return input;
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::colorzones, input, table (0), table (1),
                       table (2), int (p.channel),
                       int (p.mode == zone_mode::smooth));
}
}
