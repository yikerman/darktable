/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "settings.h"
#include <span>
#include <stop_token>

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
                                         bool rectangle, pixel_rect bounds);
std::vector<ashift_guide> ashift_structure (const image_buffer &input,
                                            bool raw, bool edges, bool detail,
                                            std::stop_token stop = {});
float ashift_straighten (pixel_point from, pixel_point to);

std::optional<ashift_settings> ashift_fit (ashift_settings p,
                                           pixel_rect bounds,
                                           std::span<const ashift_guide> lines,
                                           ashift_axis axis, bool control,
                                           bool shift);
ashift_settings ashift_autocrop (ashift_settings p, pixel_rect bounds,
                                 std::optional<pixel_point> center = {});
}
