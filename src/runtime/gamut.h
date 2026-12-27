/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include <HalideBuffer.h>
#include <array>
#include <lcms2_plugin.h>
#include <memory>

namespace dt
{
enum class saturation_formula
{
  jzazbz,
  ucs
};

cmsMAT3 working_to_d65 (dt_colorspaces_color_profile_type_t working);
cmsMAT3 working_from_d65 (dt_colorspaces_color_profile_type_t working);

std::array<float, 9>
working_to_lms (dt_colorspaces_color_profile_type_t working);

// 512 periodic hue bins, starting at -pi. JzAzBz stores Cz/Jz and UCS stores
// the squared colorfulness at the gamut boundary
using gamut_table = std::shared_ptr<Halide::Runtime::Buffer<float>>;
const gamut_table &gamut_boundary (dt_colorspaces_color_profile_type_t working,
                                   saturation_formula formula);
}
