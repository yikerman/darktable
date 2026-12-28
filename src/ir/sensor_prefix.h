/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_order.h"

namespace dt
{
// linear RAW already has three channels, but its leading sensor operations
// still need camera RGB at native resolution
inline std::size_t
sensor_end (const edit &image)
{
  auto end = first_rgb (image);
  if (image.input.kind == input_kind::linear_raw)
    for (auto i = end; i < image.stack.size (); ++i)
      {
        const auto &item = image.stack[i];
        if (!item.enabled)
          continue;
        if (!operation (item.params.name).accepts_rgb)
          break;
        end = i + 1;
      }
  return end;
}
}
