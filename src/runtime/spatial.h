/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/grid.h"
#include "runtime/coverage.h"

namespace dt
{
struct spatial_image
{
  image_buffer pixels;
  coverage_planes masks;
};

// what an enabled operation does to the frame of its input
frame_change change_of_frame (const settings &params,
                              const operation_frame &input);
std::optional<spatial_image> transport (const spatial_image &image,
                                        const grid_map &map,
                                        std::optional<pixel_rect> window = {});
}
