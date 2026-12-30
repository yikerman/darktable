/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/geo.h"

#include <span>
#include <vector>

namespace dt::geo
{
inline constexpr int default_outline_nodes = 10000;
inline constexpr int max_outline_nodes = 100000;

enum class place_marker
{
  none = 0,
  pin = 1,
  line = 2,
  polygon = 3
};

struct place_bounds
{
  double south, north, west, east;
  bool operator== (const place_bounds &) const = default;
};

struct search_frame
{
  std::string type;
  std::optional<place_bounds> bounds;
  bool operator== (const search_frame &) const = default;
};

struct place
{
  std::string name;
  point center;
  std::vector<point> outline{};
  place_marker marker = place_marker::none;
  // manual coordinates and older presets have no search framing
  std::optional<search_frame> search{};
  bool operator== (const place &) const = default;
};

std::vector<place> parse_places (std::string_view xml,
                                 std::size_t limit = default_outline_nodes);
std::string encode_place (const place &entry);
place decode_place (std::string_view text);
std::vector<point> map_track (std::span<const point> line, std::size_t limit);
}
