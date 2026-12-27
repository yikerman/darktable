/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"

namespace dt
{
enum class gamut_flag : std::uint8_t
{
  inside,
  bright,
  dark,
  saturated
};
sample_buffer<std::uint8_t>
gamut_flags (const image_buffer &input,
             dt_colorspaces_color_profile_type_t working,
             const bound_target &target, float lower = 0, float upper = 1);

encoded_image deliver_pixels (const render_request &request,
                              const evaluated_image &image,
                              xyz_encoding xyz = xyz_encoding::icc_d50);
}
