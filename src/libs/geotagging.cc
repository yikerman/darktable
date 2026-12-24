/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "libs/geotagging.hpp"

#include <exiv2/exiv2.hpp>
#include <glib.h>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::geo
{
namespace
{
using date = std::unique_ptr<GDateTime, decltype(&g_date_time_unref)>;

date _date(std::string_view text, std::string_view zone)
{
  std::unique_ptr<GTimeZone, decltype(&g_time_zone_unref)> tz(
      zone.empty() ? nullptr : g_time_zone_new_identifier(std::string(zone).c_str()), g_time_zone_unref);
  if(!zone.empty() && !tz) throw std::invalid_argument("invalid camera time zone");
  date parsed(g_date_time_new_from_iso8601(std::string(text).c_str(), tz.get()), g_date_time_unref);
  if(!parsed) throw std::invalid_argument("invalid capture time");
  return parsed;
}

std::optional<double> _degrees(const Exiv2::ExifData &tags, const char *field, const char *reference,
                               char positive, char negative, int limit)
{
  const auto value = tags.findKey(Exiv2::ExifKey(field));
  const auto ref = tags.findKey(Exiv2::ExifKey(reference));
  if(value == tags.end() || ref == tags.end() || value->count() != 3) return {};
  const auto direction = ref->toString();
  if(direction.size() != 1 || (direction[0] != positive && direction[0] != negative)) return {};
  double degrees = 0;
  for(int i = 0; i < 3; ++i)
  {
    const auto [num, den] = value->toRational(i);
    if(den <= 0 || num < 0) return {};
    const double component = double(num) / den;
    if(i && component >= 60) return {};
    degrees += component / (i == 0 ? 1 : i == 1 ? 60 : 3600);
  }
  if(degrees > limit) return {};
  return direction[0] == negative ? -degrees : degrees;
}

point _between(point a, point b, double t)
{
  // interpolate on the unit sphere, including across the antimeridian
  constexpr double radians = std::numbers::pi / 180;
  const auto unit = [=](point p) {
    const double lat = p.latitude * radians, lon = p.longitude * radians;
    return std::array{std::cos(lat)*std::cos(lon), std::cos(lat)*std::sin(lon), std::sin(lat)};
  };
  const auto u = unit(a), v = unit(b);
  const double angle = std::acos(std::clamp(u[0]*v[0] + u[1]*v[1] + u[2]*v[2], -1., 1.));
  if(angle >= std::numbers::pi - 1e-9) throw std::invalid_argument("ambiguous antipodal track segment");
  const double s = angle < 1e-7 ? 1-t : std::sin((1-t)*angle) / std::sin(angle);
  const double r = angle < 1e-7 ? t : std::sin(t*angle) / std::sin(angle);
  const double x = s*u[0] + r*v[0], y = s*u[1] + r*v[1], z = s*u[2] + r*v[2];
  point p{std::atan2(z, std::hypot(x,y)) / radians, std::atan2(y,x) / radians};
  if(a.elevation && b.elevation) p.elevation = std::lerp(*a.elevation, *b.elevation, t);
  return p;
}
}

metadata_fields read_fields(std::span<const std::uint8_t> bytes)
{
  metadata_fields fields;
  try
  {
    auto file = Exiv2::ImageFactory::open(bytes.data(), bytes.size());
    file->readMetadata();
    const auto &exif = file->exifData();
    const auto text = [&](const char *name) {
      auto tag = exif.findKey(Exiv2::ExifKey(name));
      return tag == exif.end() ? std::string{} : tag->toString();
    };
    auto time = text("Exif.Photo.DateTimeOriginal");
    if(time.empty()) time = text("Exif.Image.DateTime");
    if(time.size() == 19 && time[4] == ':' && time[7] == ':' && time[10] == ' ')
    {
      time[4] = time[7] = '-';
      time[10] = 'T';
      const auto subsecond = text("Exif.Photo.SubSecTimeOriginal");
      if(!subsecond.empty() && subsecond.find_first_not_of("0123456789") == std::string::npos)
        time += "." + subsecond.substr(0, 6);
      time += text("Exif.Photo.OffsetTimeOriginal");
      try
      {
        _date(time, "UTC");
        fields.emplace("capture_time", time);
      }
      catch(const std::invalid_argument &) {} // zero-filled EXIF dates carry no usable capture time
    }
    const auto latitude = _degrees(exif, "Exif.GPSInfo.GPSLatitude", "Exif.GPSInfo.GPSLatitudeRef", 'N', 'S', 90);
    const auto longitude = _degrees(exif, "Exif.GPSInfo.GPSLongitude", "Exif.GPSInfo.GPSLongitudeRef", 'E', 'W', 180);
    if(latitude && longitude)
    {
      point p{*latitude, *longitude};
      auto alt = exif.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSAltitude"));
      if(alt != exif.end() && alt->count() == 1)
      {
        const auto [num, den] = alt->toRational();
        if(den > 0) p.elevation = (text("Exif.GPSInfo.GPSAltitudeRef") == "1" ? -1 : 1) * double(num) / den;
      }
      fields.emplace("gps", encode(p));
    }
  }
  catch(const Exiv2::Error &) {} // decoded formats such as PFM need not have an Exiv2 reader
  return fields;
}

timestamp parse_time(std::string_view value, std::string_view camera_zone)
{
  const auto date = _date(value, camera_zone);
  return timestamp(std::chrono::seconds(g_date_time_to_unix(date.get()))
                   + std::chrono::microseconds(g_date_time_get_microsecond(date.get())));
}

std::string shift_time(std::string_view value, std::string_view camera_zone, std::chrono::microseconds offset)
{
  const auto initial = _date(value, camera_zone);
  date shifted(g_date_time_add(initial.get(), offset.count()), g_date_time_unref);
  if(!shifted) throw std::invalid_argument("capture time outside supported range");
  const std::unique_ptr<char, decltype(&g_free)> formatted(g_date_time_format_iso8601(shifted.get()), g_free);
  return formatted.get();
}

std::optional<point> interpolate(std::span<const segment> track, timestamp time)
{
  for(const auto &part : track)
  {
    const auto &samples = part.samples;
    if(!part.enabled || samples.empty() || time < samples.front().time || time > samples.back().time) continue;
    const auto it = std::ranges::lower_bound(samples, time, {}, &fix::time);
    if(it->time == time) return it->gps;
    const auto &a = *(it - 1);
    return _between(a.gps, it->gps, double((time - a.time).count()) / (it->time - a.time).count());
  }
  return {};
}

edits match(std::span<const segment> track, const photographs &photos, std::span<const version_id> targets,
            std::string_view camera_zone, std::chrono::microseconds offset)
{
  edits changes;
  for(const auto id : targets)
  {
    const auto &before = photos.at(id);
    if(before.capture_time.empty()) continue;
    if(auto p = interpolate(track, parse_time(before.capture_time, camera_zone) + offset))
      changes[id] = {before, {*p, before.capture_time}};
  }
  return changes;
}
}
