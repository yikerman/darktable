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

struct assignments
{
  std::vector<std::size_t> counts;
  std::vector<version_id> selected;
  edits times, locations;
};

class track_file
{
public:
  explicit track_file (std::vector<segment> tracks);
  assignments match (const photographs &photos, std::string_view camera_zone,
                     std::chrono::microseconds offset = {}) const;
  std::span<const segment>
  parts () const
  {
    return segments;
  }
  void
  enable (std::size_t index, bool active)
  {
    segments[index].enabled = active;
  }

private:
  std::vector<segment> segments;
  segment route;
};

edits adjust_time (const photographs &photos, std::chrono::microseconds offset,
                   std::string_view fixed = {});
}
