/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/geo.h"

#include <charconv>
#include <cmath>
#include <glib.h>
#include <memory>
#include <stdexcept>

namespace dt::geo
{
static void
_validate (point p)
{
  if (!(std::abs (p.latitude) <= 90 && std::abs (p.longitude) <= 180)
      || (p.elevation && !std::isfinite (*p.elevation)))
    throw std::invalid_argument ("invalid geographic coordinates");
}

std::string
encode (point p)
{
  _validate (p);
  const auto number = [] (double x)
    {
      char buffer[64];
      const auto end = std::to_chars (buffer, buffer + sizeof (buffer), x).ptr;
      return std::string (buffer, end);
    };
  auto s = number (p.latitude) + "," + number (p.longitude);
  if (p.elevation)
    s += "," + number (*p.elevation);
  return s;
}

point
parse_point (std::string_view s)
{
  const auto number = [&]
    {
      while (s.starts_with (' '))
        s.remove_prefix (1);
      double v;
      const auto result
          = std::from_chars (s.data (), s.data () + s.size (), v);
      if (result.ec != std::errc{})
        throw std::invalid_argument ("invalid geographic coordinate");
      s.remove_prefix (result.ptr - s.data ());
      while (s.starts_with (' '))
        s.remove_prefix (1);
      return v;
    };
  const auto next = [&]
    {
      if (!s.starts_with (','))
        throw std::invalid_argument ("expected latitude, longitude");
      s.remove_prefix (1);
      return number ();
    };
  point p{ number (), next () };
  if (!s.empty ())
    p.elevation = next ();
  if (!s.empty ())
    throw std::invalid_argument ("unexpected geographic coordinate");
  _validate (p);
  return p;
}

namespace
{
using date = std::unique_ptr<GDateTime, decltype (&g_date_time_unref)>;

date
_date (std::string_view text, std::string_view zone)
{
  std::unique_ptr<GTimeZone, decltype (&g_time_zone_unref)> tz (
      zone.empty () ? nullptr
                    : g_time_zone_new_identifier (std::string (zone).c_str ()),
      g_time_zone_unref);
  if (!zone.empty () && !tz)
    throw std::invalid_argument ("invalid camera time zone");
  date parsed (
      g_date_time_new_from_iso8601 (std::string (text).c_str (), tz.get ()),
      g_date_time_unref);
  if (!parsed)
    throw std::invalid_argument ("invalid capture time");
  return parsed;
}
}

timestamp
parse_time (std::string_view value, std::string_view camera_zone)
{
  const auto date = _date (value, camera_zone);
  return timestamp (
      std::chrono::seconds (g_date_time_to_unix (date.get ()))
      + std::chrono::microseconds (g_date_time_get_microsecond (date.get ())));
}

std::string
shift_time (std::string_view value, std::string_view camera_zone,
            std::chrono::microseconds offset)
{
  const auto initial = _date (value, camera_zone);
  date shifted (g_date_time_add (initial.get (), offset.count ()),
                g_date_time_unref);
  if (!shifted)
    throw std::invalid_argument ("capture time outside supported range");
  const std::unique_ptr<char, decltype (&g_free)> formatted (
      g_date_time_format_iso8601 (shifted.get ()), g_free);
  return formatted.get ();
}
}
