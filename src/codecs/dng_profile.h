/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"

namespace Exiv2
{
class Image;
}

namespace dt
{
// the calibration of a DNG with three colors. it sets the camera matrix, which
// is the one whose light is nearest to D65
void read_calibration (input_facts &facts, const Exiv2::Image &file);

// use the same temperature estimate for calibration and scene whites
double dng_temperature (double x, double y);

// DNG camera profiles are TIFF files with a signature of their own
bool is_dcp (std::span<const std::uint8_t> bytes);
// throws std::invalid_argument for one that cannot be used
dng_profile read_dcp (std::span<const std::uint8_t> bytes);
}
