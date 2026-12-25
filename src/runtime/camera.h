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
// contribution of each sensor color to three others, one column per color.
// the fourth is zero for three-color sensors
using sensor_columns = std::array<float, 12>;

// from a sensor that was balanced for D65 to XYZ D50. it uses the assigned
// profile, the camera matrix or, without both, the working space
sensor_columns camera_to_xyz (const input_facts &facts,
                              dt_colorspaces_color_profile_type_t working);

// the light of the scene as XYZ, relative to Y=1. the gains are those that
// balanced the sensor
std::array<float, 3>
camera_illuminant (const input_facts &facts, const sensor_levels &gains,
                   dt_colorspaces_color_profile_type_t working);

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
