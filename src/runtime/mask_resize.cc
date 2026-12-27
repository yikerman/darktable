/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/mask_resize.h"
#include "kernels/mask_offset.h"
#include "runtime/masks/draw.h"
#include <algorithm>
#include <cmath>

namespace dt::masks
{
namespace
{
struct box
{
  double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
  void
  include (mask_point k, pixel_rect bounds)
  {
    const auto x = double (k.x) * bounds.width,
               y = double (k.y) * bounds.height;
    x0 = std::min (x0, x);
    y0 = std::min (y0, y);
    x1 = std::max (x1, x);
    y1 = std::max (y1, y);
  }
};
}

double
path_extent (const stroke &path, pixel_rect bounds)
{
  box area;
  for (const auto &k : path.knots)
    area.include (k.point, bounds);
  return std::max ({ 1., area.x1 - area.x0, area.y1 - area.y0 });
}

trace_grid
grid (const stroke &path, pixel_rect bounds, double shift, int resolution)
{
  box area;
  for (const auto &k : path.knots)
    {
      area.include (k.point, bounds);
      if (k.in)
        area.include (*k.in, bounds);
      if (k.out)
        area.include (*k.out, bounds);
    }
  const auto width = std::max (1., area.x1 - area.x0),
             height = std::max (1., area.y1 - area.y0);
  // keep space outside the photograph for paths that grow through the edge
  const auto pad
      = std::max (0., shift) + std::max (2., .02 * std::max (width, height));
  const auto scale
      = std::min (2., resolution / (std::max (width, height) + 2 * pad));
  const auto size = [&] (double d)
    { return std::max (1, int (std::lround ((d + 2 * pad) * scale))); };
  return { { 0, 0, size (width), size (height) },
           area.x0 - pad,
           area.y0 - pad,
           scale,
           bounds };
}

mask_point
trace_grid::normalized (pixel_point p) const
{
  return { float ((x + p.x / scale) / image.width),
           float ((y + p.y / scale) / image.height) };
}
stroke
trace_grid::project (stroke path) const
{
  auto map = [&] (mask_point &p)
    {
      p = { float ((double (p.x) * image.width - x) * scale / raster.width),
            float ((double (p.y) * image.height - y) * scale
                   / raster.height) };
    };
  for (auto &k : path.knots)
    {
      map (k.point);
      if (k.in)
        map (*k.in);
      if (k.out)
        map (*k.out);
      k.radius = 0;
    }
  return path;
}

image_buffer
offset_plane (device_chain &chain, const image_buffer &input, double shift)
{
  const auto radius
      = float (std::min (4096., std::max (.5, std::abs (shift))));
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::mask_offset, input, radius, int (shift > 0));
}

image_buffer
offset_plane (device_chain &chain, const stroke &path,
              const trace_grid &canvas, double shift)
{
  const auto filled = draw_shape (chain, canvas.project (path), canvas.raster,
                                  canvas.raster, {});
  return offset_plane (chain, filled, shift * canvas.scale);
}
}
