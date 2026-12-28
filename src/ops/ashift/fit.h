/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "settings.h"
#include <span>

namespace dt::ops
{
struct ashift_guide
{
  ashift_line line;
  double weight = 1;
  bool selected = true, relevant = true;
  bool vertical (pixel_rect bounds) const;
};
enum class ashift_axis
{
  vertical,
  horizontal,
  both
};

std::vector<ashift_guide> ashift_guides (const ashift_settings &p,
                                         bool rectangle,
                                         const control_projection &path,
                                         int exif = 1);
float ashift_straighten (pixel_point from, pixel_point to);

std::optional<ashift_settings> ashift_fit (ashift_settings p,
                                           const grid_map &axes,
                                           std::span<const ashift_guide> lines,
                                           ashift_axis axis, bool control,
                                           bool shift, bool portrait);
ashift_settings ashift_autocrop (ashift_settings p, pixel_rect bounds,
                                 std::optional<pixel_point> center = {});
}
