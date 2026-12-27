/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/analysis.h"
#include "runtime/gamut.h"

namespace dt::ops
{
scope_counts saturation_histogram (device_chain &, const image_buffer &,
                                   dt_colorspaces_color_profile_type_t,
                                   saturation_formula);
std::array<float, 3> picked_saturation (const picker_values &,
                                        dt_colorspaces_color_profile_type_t,
                                        saturation_formula);
}
