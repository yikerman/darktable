/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/spatial.h"
#include "kernels/copy_window.h"
#include "kernels/reorient.h"
#include "kernels/resample.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace dt
{
image_buffer
window_of (device_chain &chain, const image_buffer &image, pixel_rect region)
{
  if (region == image.bounds ())
    return image;
  if (!contains (image.bounds (), region))
    throw std::out_of_range ("window outside image");
  if (chain.target () == backend::cpu)
    return image.crop (region);
  return invoke_image (chain, region, image.format (), image.grid (),
                       kernels::copy_window, image, 0, 0);
}

std::optional<image_buffer>
transport (device_chain &chain, const image_buffer &input, const grid_map &map,
           pixel_filter filter, std::optional<pixel_rect> wanted)
{
  const auto bounds = map.bounds ();
  const auto window
      = wanted ? intersection (bounds, *wanted) : std::optional{ bounds };
  if (!window)
    return {};

  // an available input can be a halo around a small output tile. keep its
  // coordinates on the full oriented lattice so taps agree across tile
  // boundaries.
  const auto given = input.bounds ();
  const auto r = intersection (given, map.area).value ();
  int x = r.x - map.area.x, y = r.y - map.area.y;
  if (map.dx < 0)
    x = map.area.width - r.width - x;
  if (map.dy < 0)
    y = map.area.height - r.height - y;
  const pixel_rect rect = map.transpose
                              ? pixel_rect{ y, x, r.height, r.width }
                              : pixel_rect{ x, y, r.width, r.height };
  const bool resampled = map.grid != sample_grid{};
  if (!resampled && !contains (rect, *window))
    throw std::invalid_argument ("window outside the available samples");
  const auto area = resampled ? rect : *window;

  // the sample of the input for the first one of the area
  const int along = map.transpose ? area.y - rect.y : area.x - rect.x,
            across = map.transpose ? area.x - rect.x : area.y - rect.y;
  const int first
      = r.x - given.x + (map.dx < 0 ? r.width - 1 : 0) + map.dx * along,
      row = r.y - given.y + (map.dy < 0 ? r.height - 1 : 0) + map.dy * across;
  const auto oriented
      = invoke_image (chain, area, input.format (), {}, kernels::reorient,
                      input, map.transpose, first, row, map.dx, map.dy);
  if (!resampled)
    return oriented;

  return resample (chain, oriented, *window, map.grid, filter);
}

double
sampling_radius (pixel_filter filter, double scale)
{
  return filter_width (filter) / std::min (1., scale);
}

image_buffer
resample (device_chain &chain, const image_buffer &input, pixel_rect window,
          sample_grid grid, pixel_filter filter, pixel_point origin)
{
  const auto scale = grid.scale;
  const auto taps = std::ceil (2 * sampling_radius (filter, scale));
  if (taps > INT_MAX || scale > std::numeric_limits<float>::max ())
    throw std::length_error ("unrepresentable sampling support");
  return invoke_image (chain, window, input.format (), grid, kernels::resample,
                       input, 0, 0, grid.offset_x + origin.x,
                       grid.offset_y + origin.y, scale, filter_width (filter),
                       is_lanczos (filter), int (taps));
}
}
