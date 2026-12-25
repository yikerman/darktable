/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/map_regions.h"

namespace dt::geo
{
struct fix
{
  point gps;
  timestamp time;
};

struct segment
{
  std::string name;
  std::vector<fix> samples;
  bool enabled = true;
};

std::vector<segment> parse_gpx (std::string_view xml);
std::optional<point> interpolate (std::span<const segment> track,
                                  timestamp time);

edits match (std::span<const segment> track, const photographs &photos,
             std::span<const version_id> targets, std::string_view camera_zone,
             std::chrono::microseconds offset = {});
}
