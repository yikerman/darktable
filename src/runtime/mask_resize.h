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

struct contour
{
  stroke path;
  bool hole;
};
std::vector<contour> trace_coverage (const image_buffer &plane,
                                     float threshold = .5f, int cleanup = 10,
                                     double smoothing = 0,
                                     float feather = .0005f,
                                     bool below = false);

struct path_quality
{
  int resolution = 2048;
  bool smooth = true;
  bool operator== (const path_quality &) const = default;
};
std::optional<stroke> trace_path (const image_buffer &plane,
                                  const trace_grid &canvas, const stroke &path,
                                  double offset, bool smooth);
std::optional<stroke> resize_path (const stroke &path, pixel_rect bounds,
                                   double offset, path_quality quality,
                                   backend device = backend::cpu,
                                   std::stop_token stop = {});
}
