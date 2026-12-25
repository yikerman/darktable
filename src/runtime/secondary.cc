/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/secondary.h"
#include "dt_hl_overlay_cpu.h"
#include "runtime/point.h"

#include <stdexcept>

namespace dt
{
image_buffer
apply_overlay (const image_buffer &input, pixel_rect canvas,
               const image_buffer &layer,
               dt_colorspaces_color_profile_type_t layer_space,
               dt_colorspaces_color_profile_type_t working)
{
  if (layer.format () != sample_format{ color_model::rgb, channel_role::alpha }
      || input.format ().model != color_model::rgb
      || layer.grid () != input.grid ())
    throw std::invalid_argument ("incompatible overlay samples");
  const auto rgb = layer_space == working
                       ? layer
                       : lab_to_rgb (rgb_to_lab (layer, layer_space), working);
  auto result = image_buffer::allocate (input.bounds (), input.format (),
                                        input.grid ());
  if (dt_hl_overlay_cpu (input.raw (), rgb.raw (), canvas.x, canvas.y, 0, 0, 1,
                         0, 1, 1, 1, result.raw ()))
    throw std::runtime_error ("overlay failed");
  return result;
}
}
