/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/grid.h"
#include "core/decoded_image.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace dt
{
transform<space::input, space::output>
input_facts::sensor_geometry (pixel_rect frame) const
{
  if (!fuji_rotation_pos)
    return grid_map (frame, exif_orientation);

  // iop/rotatepixels.c:209-238 keeps even dimensions inside the diamond,
  // allowing for the two-pixel support of bicubic interpolation
  const auto side
      = [] (int span) { return (int (std::numbers::sqrt2 * span) - 2) & ~1; };
  const int pivot = fuji_rotation_pos;
  const pixel_rect upright{ 0, 0, side (pivot), side (frame.width - pivot) };
  using change = transform<space::input, space::output>;
  const change rotate{
    tag<space::output> (upright),
    [pivot] (point_in<space::input> p) -> point_in<space::output>
      {
        return { (p.x - p.y + pivot) / std::numbers::sqrt2,
                 (p.x + p.y - pivot) / std::numbers::sqrt2 };
      },
    [pivot] (point_in<space::output> p) -> point_in<space::input>
      {
        return { (p.x + p.y) / std::numbers::sqrt2,
                 pivot + (p.y - p.x) / std::numbers::sqrt2 };
      }
  };
  return rotate | change (grid_map (upright, exif_orientation));
}

std::uint8_t
bayer_pattern::at (int x, int y) const
{
  return sites[(y & 1) * 2 + (x & 1)];
}

std::uint32_t
bayer_pattern::filters () const
{
  const unsigned cell
      = sites[0] | (sites[1] << 2) | (sites[2] << 4) | (sites[3] << 6);
  return cell * 0x01010101u;
}

grid_map::grid_map (pixel_rect active, int orientation, sample_grid output)
    : area (active), grid (output)
{
  area.validate ();
  grid.validate ();
  if (orientation < 1 || orientation > 8)
    throw std::invalid_argument ("unknown EXIF orientation");
  transpose = orientation >= 5;
  dx = orientation == 2 || orientation == 3 || orientation == 7
               || orientation == 8
           ? -1
           : 1;
  dy = orientation == 3 || orientation == 4 || orientation == 6
               || orientation == 7
           ? -1
           : 1;
  x0 = dx > 0 ? 0 : area.width - 1;
  y0 = dy > 0 ? 0 : area.height - 1;
}

pixel_rect
grid_map::bounds () const
{
  const double x = std::floor (-grid.offset_x * grid.scale);
  const double y = std::floor (-grid.offset_y * grid.scale);
  const double right = std::ceil (
      ((transpose ? area.height : area.width) - grid.offset_x) * grid.scale);
  const double bottom = std::ceil (
      ((transpose ? area.width : area.height) - grid.offset_y) * grid.scale);
  if (!(x >= INT_MIN && y >= INT_MIN && right <= INT_MAX && bottom <= INT_MAX
        && right > x && bottom > y && right - x <= INT_MAX
        && bottom - y <= INT_MAX))
    throw std::length_error ("unrepresentable output grid");
  return { int (x), int (y), int (right - x), int (bottom - y) };
}

pixel_point
grid_map::forward (pixel_point p) const
{
  double x = (p.x - area.x - x0) * dx;
  double y = (p.y - area.y - y0) * dy;
  if (transpose)
    std::swap (x, y);
  return { (x + .5 - grid.offset_x) * grid.scale - .5,
           (y + .5 - grid.offset_y) * grid.scale - .5 };
}

pixel_point
grid_map::reverse (pixel_point p) const
{
  double x = (p.x + .5) / grid.scale + grid.offset_x - .5;
  double y = (p.y + .5) / grid.scale + grid.offset_y - .5;
  if (transpose)
    std::swap (x, y);
  return { area.x + x0 + dx * x, area.y + y0 + dy * y };
}

std::optional<pixel_rect>
grid_map::required (pixel_rect output, double radius) const
{
  output.validate ();
  if (!std::isfinite (radius) || radius < 0)
    throw std::invalid_argument ("invalid support radius");
  const auto a = reverse ({ output.x - .5, output.y - .5 });
  const auto b = reverse (
      { output.x + output.width - .5, output.y + output.height - .5 });
  const auto x = std::max<double> (
      area.x, std::floor (std::min (a.x, b.x) + .5 - radius));
  const auto y = std::max<double> (
      area.y, std::floor (std::min (a.y, b.y) + .5 - radius));
  const auto r = std::min<double> (
      area.x + area.width, std::ceil (std::max (a.x, b.x) + .5 + radius));
  const auto d = std::min<double> (
      area.y + area.height, std::ceil (std::max (a.y, b.y) + .5 + radius));
  if (r <= x || d <= y)
    return {};
  return pixel_rect{ int (x), int (y), int (r - x), int (d - y) };
}

bayer_pattern
grid_map::oriented (bayer_pattern sensor) const
{
  // phase belongs to the oriented full-resolution lattice, before resampling
  const int x = area.x + x0, y = area.y + y0;
  const auto a = sensor.at (x ^ 1, y), b = sensor.at (x, y ^ 1);
  return { { sensor.at (x, y), transpose ? b : a, transpose ? a : b,
             sensor.at (x ^ 1, y ^ 1) } };
}
}
