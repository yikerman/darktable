/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

// positions and times in the text form that the library stores
namespace dt::geo
{
struct point
{
  double latitude, longitude;
  std::optional<double> elevation{};
  bool operator== (const point &) const = default;
};

std::string encode (point p);
point parse_point (std::string_view value);

using timestamp = std::chrono::sys_time<std::chrono::microseconds>;
timestamp parse_time (std::string_view value,
                      std::string_view camera_zone = {});
std::string shift_time (std::string_view value, std::string_view camera_zone,
                        std::chrono::microseconds offset);
}
