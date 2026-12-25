/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/coverage.h"
#include "develop/render/grid.h"

namespace dt
{
struct spatial_image
{
  image_buffer pixels;
  coverage_planes masks;
};

// the complete frame after an enabled operation
pixel_rect output_frame(const settings &params, pixel_rect input);
std::optional<pixel_rect> intersection(pixel_rect a, pixel_rect b);
std::optional<spatial_image> transport(const spatial_image &image, const grid_map &map,
                                       std::optional<pixel_rect> window = {});
}
