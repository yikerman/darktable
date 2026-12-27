/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/masks/shape.h"
#include <complex>

namespace dt::masks
{
// the outline uses raster pixels, the original knots fractions of the same
// raster
using outline = std::vector<std::complex<double>>;
stroke fit_outline (outline points, const stroke &anchors, pixel_rect bounds,
                    double offset, double tolerance);
}
