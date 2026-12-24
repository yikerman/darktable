/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/map_regions.h"

#include <charconv>
#include <cmath>
#include <stdexcept>

namespace dt::geo
{
static void _validate(point p)
{
  if(!(std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180)
     || (p.elevation && !std::isfinite(*p.elevation)))
    throw std::invalid_argument("invalid geographic coordinates");
}

std::string encode(point p)
{
  _validate(p);
  const auto number = [](double x) {
    char buffer[64];
    const auto end = std::to_chars(buffer, buffer + sizeof(buffer), x).ptr;
    return std::string(buffer, end);
  };
  auto s = number(p.latitude) + "," + number(p.longitude);
  if(p.elevation) s += "," + number(*p.elevation);
  return s;
}

point parse_point(std::string_view s)
{
  const auto number = [&] {
    while(s.starts_with(' ')) s.remove_prefix(1);
    double v;
    const auto result = std::from_chars(s.data(), s.data() + s.size(), v);
    if(result.ec != std::errc{}) throw std::invalid_argument("invalid geographic coordinate");
    s.remove_prefix(result.ptr - s.data());
    while(s.starts_with(' ')) s.remove_prefix(1);
    return v;
  };
  const auto next = [&] {
    if(!s.starts_with(',')) throw std::invalid_argument("expected latitude, longitude");
    s.remove_prefix(1);
    return number();
  };
  point p{number(), next()};
  if(!s.empty()) p.elevation = next();
  if(!s.empty()) throw std::invalid_argument("unexpected geographic coordinate");
  _validate(p);
  return p;
}

bool contains(const region &area, point p)
{
  // work in the local longitude interval, even when the region crosses 180 degrees
  const auto &points = area.vertices;
  const auto first = points.front();
  const auto lon = [&](point v) { return std::remainder(v.longitude - first.longitude, 360.); };
  const double x = lon(p), y = p.latitude;
  if(area.kind != shape::polygon)
  {
    const double w = lon(points[1]), h = points[1].latitude - first.latitude;
    const double u = 2 * x / w - 1, v = 2 * (y - first.latitude) / h - 1;
    if(area.kind == shape::ellipse) return u * u + v * v <= 1;
    return std::abs(u) <= 1 && std::abs(v) <= 1;
  }

  bool inside = false;
  point a = points.back();
  for(const auto b : points)
  {
    const double ax = lon(a), bx = lon(b);
    const double cross = (bx - ax) * (y - a.latitude) - (b.latitude - a.latitude) * (x - ax);
    if(cross == 0 && (x - ax) * (x - bx) <= 0 && (y - a.latitude) * (y - b.latitude) <= 0)
      return true;
    if((a.latitude > y) != (b.latitude > y) && ((cross > 0) == (b.latitude > a.latitude)))
      inside = !inside;
    a = b;
  }
  return inside;
}
}
