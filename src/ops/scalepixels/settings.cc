/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
pixel_aspect_grid::pixel_aspect_grid (const scalepixels_settings &settings,
                                      const operation_frame &frame)
    : output (tag<space::output> (frame.bounds))
{
  const auto input = frame.bounds;
  const auto ratio = settings.pixel_aspect_ratio;
  const auto exif = grid_map (input, frame.facts->exif_orientation);
  const bool scale_y = ratio < 1;
  vertical = scale_y != exif.transpose;
  direction = scale_y ? exif.dy : exif.dx;
  first = vertical ? input.y : input.x;
  extent = vertical ? input.height : input.width;
  const auto stretch
      = [=] (float x) { return scale_y ? x / ratio : x * ratio; };
  const double start = std::floor (stretch (first));
  const double length = std::ceil (stretch (extent));
  if (start < INT_MIN || start + length > INT_MAX || length > INT_MAX)
    throw std::length_error ("unrepresentable pixel aspect grid");
  output_first = int (start);
  output_extent = int (length);
  (vertical ? output.y : output.x) = output_first;
  (vertical ? output.height : output.width) = output_extent;
  source_step = float (extent) / float (output_extent);
  input_anchor = first + (direction < 0 ? extent - 1 : 0);
  output_anchor = output_first + (direction < 0 ? output_extent - 1 : 0);
}

double
pixel_aspect_grid::forward (double p) const
{
  return output_anchor + (p - input_anchor) * output_extent / extent;
}

double
pixel_aspect_grid::reverse (double q) const
{
  return input_anchor + (q - output_anchor) * extent / output_extent;
}

input_area
pixel_aspect_grid::needs (output_area window) const
{
  auto required = next (window);
  const int begin = (vertical ? window.y : window.x) - output_first;
  const int count = vertical ? window.height : window.width;
  const int end = begin + count - 1;
  const int lo = direction > 0 ? begin : output_extent - 1 - end;
  const int hi = direction > 0 ? end : output_extent - 1 - begin;
  // match the tap centers before applying the EXIF reflection
  const int left = std::max (0, int (std::floor (lo * source_step)) - support);
  const int right
      = std::min (extent, int (std::floor (hi * source_step)) + support + 1);
  (vertical ? required.y : required.x)
      = first + (direction > 0 ? left : extent - right);
  (vertical ? required.height : required.width) = right - left;
  return required;
}

static frame_change
_geometry (const scalepixels_settings &p, const operation_frame &frame)
{
  if (p.pixel_aspect_ratio == 1)
    return unchanged (frame.bounds);
  const pixel_aspect_grid grid (p, frame);
  return { .bounds = grid.output,
           .forward
           = [grid] (point_in<space::input> q) -> point_in<space::output>
             {
               return grid.vertical
                          ? point_in<space::output>{ q.x, grid.forward (q.y) }
                          : point_in<space::output>{ grid.forward (q.x), q.y };
             },
           .reverse
           = [grid] (point_in<space::output> q) -> point_in<space::input>
             {
               return grid.vertical
                          ? point_in<space::input>{ q.x, grid.reverse (q.y) }
                          : point_in<space::input>{ grid.reverse (q.x), q.y };
             } };
}

static input_area
_needs (const scalepixels_settings &p, const operation_frame &frame,
        output_area window)
{
  if (p.pixel_aspect_ratio == 1)
    return next (window);
  return pixel_aspect_grid (p, frame).needs (window);
}

using s = scalepixels_settings;
extern const operation_spec scalepixels_spec = operation_definition<s>{
  .label = N_ ("scale pixels"),
  .model = color_model::rgb,
  .fields = { { .key = "pixel_aspect_ratio",
                .value = &s::pixel_aspect_ratio,
                .label = N_ ("pixel aspect ratio"),
                .min = .5,
                .max = 2,
                .step = .01,
                .tooltip = N_ ("adjust pixel aspect ratio") } },
  .needs = _needs,
  .geometry = _geometry,
  .order = 12,
  .instances = instance_policy::single,
  .unsafe_copy = true,
  .preserve_on_overwrite = true
};
}
