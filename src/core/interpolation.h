/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt
{
enum class pixel_filter
{
  bilinear,
  bicubic,
  lanczos2,
  lanczos3
};

struct interpolation_filters
{
  pixel_filter warp = pixel_filter::bicubic;
  pixel_filter scaling = pixel_filter::lanczos3;
  bool operator== (const interpolation_filters &) const = default;
};

constexpr int
filter_width (pixel_filter filter)
{
  return filter == pixel_filter::bilinear   ? 1
         : filter == pixel_filter::lanczos3 ? 3
                                            : 2;
}

constexpr bool
is_lanczos (pixel_filter filter)
{
  return filter == pixel_filter::lanczos2 || filter == pixel_filter::lanczos3;
}
}
