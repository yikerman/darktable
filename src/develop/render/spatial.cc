/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/spatial.h"
#include "dt_hl_reorient_cpu.h"
#include "dt_hl_resample_cpu.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <stdexcept>

namespace dt
{
pixel_rect crop_area(pixel_rect input, const crop &s)
{
  input.validate();
  if(!(s.left >= 0 && s.left < s.right && s.right <= 1
     && s.top >= 0 && s.top < s.bottom && s.bottom <= 1))
    throw std::invalid_argument("invalid crop");
  const auto edge = [](float f, int extent) { return int(std::round(double(f) * extent)); };
  const auto x = edge(s.left, input.width), y = edge(s.top, input.height);
  pixel_rect result{input.x + x, input.y + y,
                    edge(s.right, input.width) - x, edge(s.bottom, input.height) - y};
  result.validate();
  return result;
}

std::optional<pixel_rect> intersection(pixel_rect a, pixel_rect b)
{
  a.validate();
  b.validate();
  const auto x = std::max(a.x, b.x), y = std::max(a.y, b.y);
  const auto r = std::min(a.x + a.width, b.x + b.width), d = std::min(a.y + a.height, b.y + b.height);
  if(r <= x || d <= y) return {};
  return pixel_rect{x, y, r - x, d - y};
}

static image_buffer _map(const image_buffer &input, const grid_map &map, pixel_rect window)
{
  const auto source = input.crop(map.area);
  const auto full = map.transpose ? pixel_rect{0, 0, map.area.height, map.area.width}
                                  : pixel_rect{0, 0, map.area.width, map.area.height};
  auto oriented = image_buffer::allocate(full, input.format());
  if(dt_hl_reorient_cpu(source.raw(), map.transpose, map.x0, map.y0, map.dx, map.dy, oriented.raw()))
    throw std::runtime_error("orientation failed");
  if(map.grid == sample_grid{}) return oriented.crop(window);

  // the same tent support applies to all channels, including shared coverage
  const auto scale = map.grid.scale;
  const auto taps = std::ceil(2 / std::min(1., scale));
  if(taps > INT_MAX || scale > std::numeric_limits<float>::max())
    throw std::length_error("unrepresentable sampling support");
  auto result = image_buffer::allocate(window, input.format(), map.grid);
  if(dt_hl_resample_cpu(oriented.raw(), 0, 0, map.grid.offset_x, map.grid.offset_y,
                        scale, 1, 0, int(taps), result.raw()))
    throw std::runtime_error("resampling failed");
  return result;
}

std::optional<spatial_image> transport(const spatial_image &image, const grid_map &map,
                                       std::optional<pixel_rect> window)
{
  const auto bounds = map.bounds();
  const auto region = window ? intersection(bounds, *window) : std::optional{bounds};
  if(!region) return {};
  spatial_image output{_map(image.pixels, map, *region), {}};
  for(const auto &[id, plane] : image.masks)
  {
    if(plane && (plane->grid() != image.pixels.grid() || plane->bounds() != image.pixels.bounds()))
      throw std::invalid_argument("unregistered coverage plane");
    output.masks.emplace(id, plane ? std::optional{_map(*plane, map, *region)} : std::nullopt);
  }
  return output;
}
}
