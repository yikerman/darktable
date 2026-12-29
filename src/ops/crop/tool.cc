/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/tool.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace dt
{
namespace
{
// one side of the crop, the input it lies in, and the edge that moves
struct side
{
  int from, extent;
  int start, length;
  int moves;

  int
  end () const
  {
    return start + length;
  }
  int
  room () const
  {
    return moves < 0   ? end () - from
           : moves > 0 ? from + extent - start
                       : extent;
  }
  int
  place (int size) const
  {
    if (moves < 0)
      return end () - size;
    if (moves > 0)
      return start;
    return std::clamp (int (std::floor (start + (length - size) / 2.)), from,
                       from + extent - size);
  }
  double
  dragged (double d) const
  {
    return length + moves * d;
  }
};

struct sides
{
  side x, y;
  sides (pixel_rect input, pixel_rect area, crop_handle h)
      : x{ input.x, input.width, area.x, area.width, h.x },
        y{ input.y, input.height, area.y, area.height, h.y }
  {
  }

  pixel_rect
  place (int width, int height) const
  {
    return { x.place (width), y.place (height), width, height };
  }

  pixel_rect
  place (double width, proportion ratio) const
  {
    const auto r = reduced (ratio);
    const int w = x.room (), h = y.room ();
    // exact sizes are multiples of the reduced ratio, too far apart for large
    // numbers
    if (std::max (r.width, r.height) <= 16 && r.width <= w && r.height <= h)
      {
        const int limit = std::min (w / r.width, h / r.height);
        const int n = int (
            std::round (std::clamp<double> (width / r.width, 1, limit)));
        return place (n * r.width, n * r.height);
      }
    const double slope = double (r.height) / r.width;
    width = std::clamp (width, 0., std::min<double> (w, h / slope));
    return place (std::max (int (std::round (width)), 1),
                  std::max (int (std::round (width * slope)), 1));
  }
};
}

proportion
reduced (proportion r)
{
  const auto common = std::gcd (r.width, r.height);
  return { r.width / common, r.height / common };
}

std::optional<crop_handle>
crop_handle_at (pixel_point p, double width, double height, double border,
                bool whole)
{
  if (!(p.x >= 0 && p.x <= width && p.y >= 0 && p.y <= height))
    return {};
  const auto edge = [&] (double at, double size)
    {
      const double reach = whole ? .45 * size : std::min (border, size / 3);
      return at < reach ? -1 : at > size - reach ? 1 : 0;
    };
  return crop_handle{ edge (p.x, width), edge (p.y, height) };
}

pixel_rect
move_crop (pixel_rect input, pixel_rect area, double dx, double dy)
{
  const auto shift = [] (double start, int from, int room)
    {
      return int (std::round (std::clamp<double> (start, from, from + room)));
    };
  area.x = shift (area.x + dx, input.x, input.width - area.width);
  area.y = shift (area.y + dy, input.y, input.height - area.height);
  return area;
}

pixel_rect
resize_crop (pixel_rect input, pixel_rect area, crop_handle handle, double dx,
             double dy, std::optional<proportion> ratio)
{
  const sides s (input, area, handle);
  const double width = s.x.dragged (dx), height = s.y.dragged (dy);
  if (!ratio)
    {
      const auto size = [] (double wanted, int room)
        { return int (std::round (std::clamp<double> (wanted, 1, room))); };
      return s.place (size (width, s.x.room ()), size (height, s.y.room ()));
    }
  const double across = height * ratio->width / ratio->height;
  // a corner follows both directions alike
  return s.place (!handle.y   ? width
                  : !handle.x ? across
                              : (width + across) / 2,
                  *ratio);
}

pixel_rect
scale_crop (pixel_rect input, pixel_rect area, crop_handle handle, double dx,
            double dy, std::optional<proportion> ratio)
{
  const double x = 1 + 2 * handle.x * dx / area.width,
               y = 1 + 2 * handle.y * dy / area.height;
  const double factor = !handle.y ? x : !handle.x ? y : std::max (x, y);
  return sides (input, area, {})
      .place (area.width * factor,
              ratio.value_or (proportion{ area.width, area.height }));
}

pixel_rect
fit_crop (pixel_rect input, pixel_rect area, std::optional<proportion> ratio)
{
  if (!ratio)
    return area;
  const double size = std::max (double (area.width) / input.width,
                                double (area.height) / input.height);
  const double largest = std::min<double> (
      input.width, double (input.height) * ratio->width / ratio->height);
  return sides (input, area, {}).place (size * largest, *ratio);
}

std::optional<proportion>
crop_ratio (const crop_settings &crop, pixel_rect original)
{
  const proportion whole{ original.width, original.height };
  switch (crop.aspect)
    {
    case crop_aspect::free:
      return {};
    case crop_aspect::original:
      return whole;
    case crop_aspect::original_turned:
      return whole.turned ();
    case crop_aspect::fixed:
      return crop.ratio;
    }
  return {};
}

static crop_settings
_fitted (crop_settings crop, pixel_rect input, pixel_rect original)
{
  crop.set_area (
      input, fit_crop (input, crop.area (input), crop_ratio (crop, original)));
  return crop;
}

static crop_settings
_turned (crop_settings crop)
{
  if (crop.aspect == crop_aspect::original)
    crop.aspect = crop_aspect::original_turned;
  else if (crop.aspect == crop_aspect::original_turned)
    crop.aspect = crop_aspect::original;
  crop.ratio = crop.ratio.turned ();
  return crop;
}

crop_settings
choose_aspect (crop_settings crop, crop_aspect aspect, proportion ratio,
               pixel_rect input, pixel_rect original)
{
  crop.aspect = aspect;
  crop.ratio = aspect == crop_aspect::fixed ? reduced (ratio) : proportion{};
  const auto r = crop_ratio (crop, original);
  if (r && (r->width > r->height) != (input.width > input.height)
      && r->width != r->height && input.width != input.height)
    crop = _turned (crop);
  return _fitted (crop, input, original);
}

crop_settings
turn_aspect (crop_settings crop, pixel_rect input, pixel_rect original)
{
  crop = _turned (crop);
  const auto ratio = crop_ratio (crop, original);
  if (!ratio)
    return crop;

  // expand about the old midline. where the frame clips that span, move
  // the left or top edge to restore the ratio
  const bool tall = ratio->height > ratio->width;
  sides box (input, crop.area (input), {});
  auto &span = tall ? box.y : box.x;
  auto &across = tall ? box.x : box.y;
  const auto [longer, shorter] = tall ? ratio->turned () : *ratio;
  const double center = span.start + .5 * span.length;
  const double radius = .5 * across.length * longer / shorter;
  const double first = std::max<double> (span.from, center - radius);
  const double last
      = std::min<double> (span.from + span.extent, center + radius);
  span.start = int (std::round (first));
  span.length = int (std::round (last)) - span.start;
  across.moves = -1;
  const double width = (last - first) * ratio->width / longer;
  crop.set_area (input, box.place (width, *ratio));
  return crop;
}

std::optional<proportion>
parse_proportion (std::string_view text)
{
  struct number
  {
    std::int64_t digits = 0, scale = 1;
  };
  constexpr std::int64_t limit = 1'000'000'000;
  const auto parse = [] (std::string_view s) -> std::optional<number>
    {
      while (s.starts_with (' '))
        s.remove_prefix (1);
      while (s.ends_with (' '))
        s.remove_suffix (1);
      number n;
      bool fraction = false;
      if (s.empty ())
        return {};
      for (const char c : s)
        {
          if ((c == '.' || c == ',') && !fraction)
            {
              fraction = true;
              continue;
            }
          if (c < '0' || c > '9' || n.digits >= limit / 10 || n.scale >= limit)
            return {};
          n.digits = 10 * n.digits + (c - '0');
          if (fraction)
            n.scale *= 10;
        }
      if (!n.digits)
        return {};
      return n;
    };
  const auto colon = text.find_first_of (":/");
  const auto a = parse (text.substr (0, colon));
  const auto b = colon == text.npos ? std::optional (number{ 1 })
                                    : parse (text.substr (colon + 1));
  if (!a || !b)
    return {};
  const auto width = a->digits * b->scale, height = b->digits * a->scale,
             common = std::gcd (width, height);
  if (width / common > limit || height / common > limit)
    return {};
  return proportion{ std::int32_t (width / common),
                     std::int32_t (height / common) };
}
}
