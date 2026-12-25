/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/geotags.h"
#include "core/geo.h"

#include <exiv2/exiv2.hpp>

namespace dt::geo
{
namespace
{
std::optional<double>
_degrees (const Exiv2::ExifData &tags, const char *field,
          const char *reference, char positive, char negative, int limit)
{
  const auto value = tags.findKey (Exiv2::ExifKey (field));
  const auto ref = tags.findKey (Exiv2::ExifKey (reference));
  if (value == tags.end () || ref == tags.end () || value->count () != 3)
    return {};
  const auto direction = ref->toString ();
  if (direction.size () != 1
      || (direction[0] != positive && direction[0] != negative))
    return {};
  double degrees = 0;
  for (int i = 0; i < 3; ++i)
    {
      const auto [num, den] = value->toRational (i);
      if (den <= 0 || num < 0)
        return {};
      const double component = double (num) / den;
      if (i && component >= 60)
        return {};
      degrees += component / (i == 0 ? 1 : i == 1 ? 60 : 3600);
    }
  if (degrees > limit)
    return {};
  return direction[0] == negative ? -degrees : degrees;
}
}

metadata_fields
read_fields (std::span<const std::uint8_t> bytes)
{
  metadata_fields fields;
  try
    {
      auto file = Exiv2::ImageFactory::open (bytes.data (), bytes.size ());
      file->readMetadata ();
      const auto &exif = file->exifData ();
      const auto text = [&] (const char *name)
        {
          auto tag = exif.findKey (Exiv2::ExifKey (name));
          return tag == exif.end () ? std::string{} : tag->toString ();
        };
      auto time = text ("Exif.Photo.DateTimeOriginal");
      if (time.empty ())
        time = text ("Exif.Image.DateTime");
      if (time.size () == 19 && time[4] == ':' && time[7] == ':'
          && time[10] == ' ')
        {
          time[4] = time[7] = '-';
          time[10] = 'T';
          const auto subsecond = text ("Exif.Photo.SubSecTimeOriginal");
          if (!subsecond.empty ()
              && subsecond.find_first_not_of ("0123456789")
                     == std::string::npos)
            time += "." + subsecond.substr (0, 6);
          time += text ("Exif.Photo.OffsetTimeOriginal");
          try
            {
              parse_time (time, "UTC");
              fields.emplace ("capture_time", time);
            }
          catch (const std::invalid_argument &)
            {
            } // zero-filled EXIF dates carry no usable capture time
        }
      const auto latitude
          = _degrees (exif, "Exif.GPSInfo.GPSLatitude",
                      "Exif.GPSInfo.GPSLatitudeRef", 'N', 'S', 90);
      const auto longitude
          = _degrees (exif, "Exif.GPSInfo.GPSLongitude",
                      "Exif.GPSInfo.GPSLongitudeRef", 'E', 'W', 180);
      if (latitude && longitude)
        {
          point p{ *latitude, *longitude };
          auto alt
              = exif.findKey (Exiv2::ExifKey ("Exif.GPSInfo.GPSAltitude"));
          if (alt != exif.end () && alt->count () == 1)
            {
              const auto [num, den] = alt->toRational ();
              if (den > 0)
                p.elevation
                    = (text ("Exif.GPSInfo.GPSAltitudeRef") == "1" ? -1 : 1)
                      * double (num) / den;
            }
          fields.emplace ("gps", encode (p));
        }
    }
  catch (const Exiv2::Error &)
    {
    } // decoded formats such as PFM need not have an Exiv2 reader
  return fields;
}
}
