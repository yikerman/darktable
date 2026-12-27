/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/export_output.h"

#include <exiv2/exiv2.hpp>

namespace dt::cases
{
inline void
select_metadata (export_output &output)
{
  output.selected_metadata
      = export_metadata{ .text = std::move (output.metadata),
                         .authors = { "Zoë" },
                         .flat_tags = { "海鸥" },
                         .location = geo::point{ -12.5, 179.25 },
                         .custom = { { "Exif.Photo.ExposureTime", "1/250" } },
                         .exif = true };
  output.metadata.clear ();
}

inline void
check_metadata (std::span<const std::uint8_t> bytes, std::string_view xml,
                int width, int height)
{
  Exiv2::ExifData exif;
  Exiv2::XmpData xmp;
  if (Exiv2::ExifParser::decode (exif, bytes.data (), bytes.size ())
          != Exiv2::bigEndian
      || exif["Exif.Image.Artist"].toString () != "Zoë"
      || exif["Exif.Photo.ExposureTime"].toString () != "1/250"
      || exif["Exif.Image.Orientation"].toInt64 () != 1
      || exif["Exif.Photo.PixelXDimension"].toInt64 () != width
      || exif["Exif.Photo.PixelYDimension"].toInt64 () != height
      || exif["Exif.GPSInfo.GPSLongitude"].toFloat (1) != 15
      || exif["Exif.GPSInfo.GPSLatitudeRef"].toString () != "S"
      || Exiv2::XmpParser::decode (xmp, std::string (xml))
      || xmp["Xmp.exif.PixelXDimension"].toInt64 () != width
      || xmp["Xmp.exif.PixelYDimension"].toInt64 () != height
      || xmp["Xmp.tiff.Orientation"].toInt64 () != 1
      || xmp["Xmp.dc.subject"].toString (0) != "海鸥"
      || xmp["Xmp.exif.GPSLatitude"].toString () != "12,30.000000S")
    throw std::runtime_error ("incorrect embedded metadata");
}
}
