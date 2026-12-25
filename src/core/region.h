/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <climits>
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace dt
{
struct pixel_rect
{
  int x, y, width, height;

  void
  validate () const
  {
    if (width <= 0 || height <= 0 || x > INT_MAX - width
        || y > INT_MAX - height)
      throw std::invalid_argument ("invalid image bounds");
  }

  bool operator== (const pixel_rect &) const = default;
};

inline std::optional<pixel_rect>
intersection (pixel_rect a, pixel_rect b)
{
  a.validate ();
  b.validate ();
  const auto x = std::max (a.x, b.x), y = std::max (a.y, b.y);
  const auto r = std::min (a.x + a.width, b.x + b.width),
             d = std::min (a.y + a.height, b.y + b.height);
  if (r <= x || d <= y)
    return {};
  return pixel_rect{ x, y, r - x, d - y };
}

inline bool
contains (pixel_rect outer, pixel_rect inner)
{
  return intersection (outer, inner) == inner;
}

// smallest rectangle around both
inline pixel_rect
hull (pixel_rect a, pixel_rect b)
{
  const auto x = std::min (a.x, b.x), y = std::min (a.y, b.y);
  return { x, y, std::max (a.x + a.width, b.x + b.width) - x,
           std::max (a.y + a.height, b.y + b.height) - y };
}

// a rectangle inside the frame, enlarged on every side as far as the frame
// allows
inline pixel_rect
grown (pixel_rect r, std::int64_t radius, pixel_rect frame)
{
  const auto x = std::max<std::int64_t> (frame.x, r.x - radius),
             y = std::max<std::int64_t> (frame.y, r.y - radius);
  const auto right
      = std::min<std::int64_t> (frame.x + frame.width, r.x + r.width + radius);
  const auto bottom = std::min<std::int64_t> (frame.y + frame.height,
                                              r.y + r.height + radius);
  return { int (x), int (y), int (right - x), int (bottom - y) };
}
}
