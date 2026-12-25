/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "ir/edit_binding.h"

namespace dt
{
// XYZ D50 relative to Y=1, one contiguous column per sensor color as in
// working_profile. the fourth is zero for three-color sensors.
struct camera_profile
{
  std::array<float, 12> to_xyz{};
  std::optional<std::array<float, 4>> as_shot_neutral;
};
camera_profile read_camera (const input_facts &facts);

// the light that a neutral of the scene had, if the sensor's colors were
// multiplied by the gains
std::array<float, 3> camera_illuminant (const camera_profile &camera,
                                        const sensor_levels &gains);

// contribution of each sensor color to the output, one column per color
using sensor_columns = std::array<float, 12>;
inline constexpr sensor_columns camera_rgb{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
sensor_columns camera_to_working (const input_facts &facts,
                                  dt_colorspaces_color_profile_type_t working);

// four colors leave the camera's space while they are combined, and the
// samples of a monochrome sensor are neutral in any space
inline bool
combined_colors (input_kind kind)
{
  return kind == input_kind::four_color || kind == input_kind::monochrome;
}
}
