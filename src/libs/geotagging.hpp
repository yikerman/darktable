/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/map_regions.h"

#include <chrono>

namespace dt::geo
{
using timestamp = std::chrono::sys_time<std::chrono::microseconds>;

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

metadata_fields read_fields(std::span<const std::uint8_t> bytes);
timestamp parse_time(std::string_view value, std::string_view camera_zone = {});
std::string shift_time(std::string_view value, std::string_view camera_zone, std::chrono::microseconds offset);
std::vector<segment> parse_gpx(std::string_view xml);
std::optional<point> interpolate(std::span<const segment> track, timestamp time);

edits match(std::span<const segment> track, const photographs &photos, std::span<const version_id> targets,
            std::string_view camera_zone, std::chrono::microseconds offset = {});
}
