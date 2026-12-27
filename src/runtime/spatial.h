/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/grid.h"
#include "runtime/device.h"

namespace dt
{
// a part of an image. image_buffer::crop() makes a view of the host samples,
// which are not there yet while a device computes them
image_buffer window_of (device_chain &chain, const image_buffer &image,
                        pixel_rect region);

// tent sampling with repeated edges. origin is the translation of the
// native image relative to the requested grid, in native pixels
image_buffer resample (device_chain &chain, const image_buffer &input,
                       pixel_rect window, sample_grid grid,
                       pixel_point origin = {});

// an image or a plane on another lattice, or nothing if none of the window
// lies in the image. the input can be a halo around what the window needs
std::optional<image_buffer> transport (device_chain &chain,
                                       const image_buffer &image,
                                       const grid_map &map,
                                       std::optional<pixel_rect> window = {});
}
