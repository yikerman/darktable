/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/masks/shape.h"
#include "runtime/device.h"

namespace dt::masks
{
struct trace_grid
{
  pixel_rect raster;
  double x, y, scale;
  pixel_rect image;
  mask_point normalized (pixel_point p) const;
  stroke project (stroke shape) const;
};
trace_grid grid (const stroke &path, pixel_rect bounds, double shift,
                 int resolution);
double path_extent (const stroke &path, pixel_rect bounds);
image_buffer offset_plane (device_chain &chain, const image_buffer &input,
                           double shift);
image_buffer offset_plane (device_chain &chain, const stroke &path,
                           const trace_grid &grid, double shift);
}
