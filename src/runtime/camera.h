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
struct operation_context;

// contribution of each sensor color to three others, one column per color.
// the fourth is zero for three-color sensors
using sensor_columns = std::array<float, 12>;

// from XYZ to the cones of CAT16 (common/chromatic_adaptation.h:92)
inline constexpr double cat16[3][3]{ { .401288, .650173, -.051461 },
                                     { -.250268, 1.204414, .045854 },
                                     { -.002079, .048952, .953127 } };

inline constexpr std::array<double, 3> d65_xyz{
  DT_D65_X / DT_D65_Y, 1, (1 - DT_D65_X - DT_D65_Y) / DT_D65_Y
};

// whether a picture can be adapted from a light with this CIE 1931
// chromaticity. all cones have to respond to it, and none may need a gain
// above 25 relative to D65, which holds for each x and y from .15 to .7
constexpr bool
usable_light (double x, double y)
{
  if (!(x > 0 && y > 0 && x + y < 1))
    return false;
  for (const auto &cone : cat16)
    {
      const auto response = [&] (double u, double v)
        { return (cone[0] * u + cone[1] * v + cone[2] * (1 - u - v)) / v; };
      if (!(25 * response (x, y) >= response (DT_D65_X, DT_D65_Y)))
        return false;
    }
  return true;
}

// XYZ relative to Y=1, or nothing if it is no usable light
std::optional<std::array<float, 3>> light_of (double x, double y, double z);

// the light of the scene as XYZ, relative to Y=1, or nothing if what the
// camera recorded is no usable one
std::optional<std::array<float, 3>>
camera_illuminant (const operation_context &context);

inline constexpr sensor_columns camera_rgb{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
// from a sensor that was balanced for D65, by the camera matrix or, without
// one, as if it was in the working space already
sensor_columns camera_to_working (const operation_context &context);

sensor_columns camera_to_pcs (const std::array<float, 9> &matrix,
                              const std::optional<fourth_channel> &fourth
                              = {});

// four colors leave the camera's space while they are combined, and the
// samples of a monochrome sensor are neutral in any space
inline bool
combined_colors (input_kind kind)
{
  return kind == input_kind::four_color || kind == input_kind::monochrome;
}
}
