/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/colorequal/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
struct colorequal_hsb
{
  float hue, saturation, brightness;
};

struct colorequal_preview
{
  image_buffer luv;
  float white;
  std::optional<colorequal_hsb> at (pixel_point point) const;
};

typed_settings colorequal_analyze (device_chain &, const image_buffer &,
                                   const bound_operation &,
                                   const operation_context &,
                                   const memory_budget &, std::stop_token);

struct colorequal_pick
{
  float mean, minimum, maximum; // turns from red, wrapping across zero
};

colorequal_hsb colorequal_cursor (device_chain &, const image_buffer &,
                                  const colorequal_settings &,
                                  const operation_context &, int x, int y);
std::optional<colorequal_pick> colorequal_hues (device_chain &,
                                                const image_buffer &,
                                                const operation_context &,
                                                pixel_rect region);
}
