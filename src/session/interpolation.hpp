/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/interpolation.h"

#include <algorithm>
#include <array>
#include <glib/gi18n.h>
#include <span>
#include <string_view>

namespace dt
{
struct filter_preference
{
  static constexpr auto group = "plugins/lighttable/export";
  const char *key;
  pixel_filter initial;
  std::span<const char *const> names;

  pixel_filter
  read (std::string_view text) const
  {
    const auto found = std::ranges::find (names, text);
    return found == names.end () ? initial
                                 : pixel_filter (found - names.begin ());
  }
};

inline constexpr std::array filter_names{ N_ ("bilinear"), N_ ("bicubic"),
                                          N_ ("lanczos2"), N_ ("lanczos3") };
inline constexpr filter_preference warp_preference{
  "pixel_interpolator_warp", interpolation_filters{}.warp,
  std::span (filter_names).first (3)
};
inline constexpr filter_preference scaling_preference{
  "pixel_interpolator", interpolation_filters{}.scaling, filter_names
};
}
