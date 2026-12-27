/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/analysis.h"
#include "runtime/coverage.h"
#include "runtime/point.h"
#include "runtime/spatial.h"

// parts of an evaluation on the host, each in a chain of its own
namespace dt::cases
{
inline std::optional<image_buffer>
make_coverage (const mask &part, const image_buffer &input,
               const image_buffer *candidate, const coverage_planes &planes,
               const image_buffer *raster = nullptr)
{
  return on_host (
      [&] (device_chain &chain)
        {
          return dt::make_coverage (chain, part, input, candidate, planes,
                                    raster);
        });
}

inline image_buffer
blend_scene (const image_buffer &input, const image_buffer &candidate,
             const instance &item, const coverage_planes &planes)
{
  return on_host (
      [&] (device_chain &chain)
        { return dt::blend_scene (chain, input, candidate, item, planes); });
}

inline image_buffer
apply_matrix (const image_buffer &rgb, const std::array<float, 9> &columns)
{
  return on_host ([&] (device_chain &chain)
                    { return dt::apply_matrix (chain, rgb, columns); });
}

inline image_buffer
rgb_to_lab (const image_buffer &rgb,
            dt_colorspaces_color_profile_type_t working)
{
  return on_host ([&] (device_chain &chain)
                    { return dt::rgb_to_lab (chain, rgb, working); });
}

inline image_buffer
lab_to_rgb (const image_buffer &lab,
            dt_colorspaces_color_profile_type_t working)
{
  return on_host ([&] (device_chain &chain)
                    { return dt::lab_to_rgb (chain, lab, working); });
}

inline std::optional<image_buffer>
transport (const image_buffer &image, const grid_map &map, pixel_filter filter,
           std::optional<pixel_rect> window = {})
{
  return on_host (
      [&] (device_chain &chain)
        { return dt::transport (chain, image, map, filter, window); });
}

inline observation
measure (const image_buffer &pixels, const measurement_request &request)
{
  return on_host ([&] (device_chain &chain)
                    { return dt::measure (chain, pixels, request); });
}
}
