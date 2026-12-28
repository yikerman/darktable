/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/geotags.h"
#include "core/geo.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <exiv2/exiv2.hpp>
#include <glib.h>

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

std::optional<int>
_rating (const std::string &text, bool percent = false)
{
  int rating;
  const auto end = text.data () + text.size ();
  const auto result = std::from_chars (text.data (), end, rating);
  if (result.ec != std::errc{} || result.ptr != end
      || rating < (percent ? 0 : -1) || rating > (percent ? 100 : 5))
    return {};
  return percent ? rating / 20 : rating;
}

void
_date (metadata_fields &fields, std::string time)
{
  if (time.empty ())
    return;
  if (time.size () >= 19 && time[4] == ':' && time[7] == ':'
      && time[10] == ' ')
    {
      time[4] = time[7] = '-';
      time[10] = 'T';
    }
  try
    {
      parse_time (time, "UTC");
      fields["capture_time"] = std::move (time);
    }
  catch (const std::invalid_argument &)
    {
    } // zero-filled dates carry no usable capture time
}

void
_descriptions (const Exiv2::Image &file, metadata_fields &metadata)
{
  const auto &iptc = file.iptcData ();
  const auto &xmp = file.xmpData ();
  const auto get = [&] (const char *key, const char *name,
                        std::initializer_list<const char *> alternatives)
    {
      if (const auto tag = xmp.findKey (Exiv2::XmpKey (name));
          tag != xmp.end () && tag->count ())
        if (auto text = tag->toString (0); !text.empty ())
          {
            metadata[key] = std::move (text);
            return;
          }
      for (const auto *alternative : alternatives)
        if (const auto tag = iptc.findKey (Exiv2::IptcKey (alternative));
            tag != iptc.end ())
          {
            const auto text = tag->toString ();
            g_autofree char *valid
                = g_utf8_make_valid (text.data (), text.size ());
            metadata[key] = valid;
            return;
          }
    };
  get ("title", "Xmp.dc.title", { "Iptc.Application2.ObjectName" });
  get ("description", "Xmp.dc.description", { "Iptc.Application2.Caption" });
  get ("rights", "Xmp.dc.rights", { "Iptc.Application2.Copyright" });
  get ("creator", "Xmp.dc.creator",
       { "Iptc.Application2.Byline", "Iptc.Application2.Writer",
         "Iptc.Application2.Contact" });
  get ("publisher", "Xmp.dc.publisher", {});
}

void
_keywords (const Exiv2::Image &file, std::set<std::string> &tags)
{
  for (const auto &field : file.iptcData ())
    if (field.key () == "Iptc.Application2.Keywords")
      {
        const auto text = field.toString ();
        g_autofree char *valid
            = g_utf8_make_valid (text.data (), text.size ());
        tags.emplace (valid);
      }
  const auto &xmp = file.xmpData ();
  for (const auto *name : { "Xmp.lr.hierarchicalSubject", "Xmp.dc.subject" })
    if (const auto tag = xmp.findKey (Exiv2::XmpKey (name)); tag != xmp.end ())
      {
        for (std::size_t i = 0; i < tag->count (); ++i)
          tags.insert (tag->toString (i));
        break;
      }
}
}

embedded_fields
read_fields (std::span<const std::uint8_t> bytes)
{
  embedded_fields fields;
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
      auto time = text ("Exif.Image.DateTimeOriginal");
      if (time.empty ())
        time = text ("Exif.Photo.DateTimeOriginal");
      if (time.size () >= 19)
        {
          time.resize (19);
          const auto subsecond = text ("Exif.Photo.SubSecTimeOriginal");
          if (!subsecond.empty ()
              && subsecond.find_first_not_of ("0123456789")
                     == std::string::npos)
            time += "." + subsecond.substr (0, 6);
          time += text ("Exif.Photo.OffsetTimeOriginal");
          _date (fields.metadata, std::move (time));
        }
      const auto &xmp = file->xmpData ();
      const auto xmp_text = [&] (const char *name)
        {
          const auto tag = xmp.findKey (Exiv2::XmpKey (name));
          return tag == xmp.end () ? std::string{} : tag->toString ();
        };
      auto created = xmp_text ("Xmp.exif.DateTimeOriginal");
      if (created.empty ())
        created = xmp_text ("Xmp.photoshop.DateCreated");
      _date (fields.metadata, std::move (created));
      fields.rating = _rating (xmp_text ("Xmp.xmp.Rating"));
      if (!fields.rating)
        fields.rating = _rating (text ("Exif.Image.Rating"));
      if (!fields.rating)
        fields.rating = _rating (text ("Exif.Image.RatingPercent"), true);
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
          fields.metadata.emplace ("gps", encode (p));
        }
      _descriptions (*file, fields.metadata);
      _keywords (*file, fields.tags);
      constexpr std::array names{ "Red", "Yellow", "Green", "Blue", "Purple" };
      if (const auto label
          = std::ranges::find (names, xmp_text ("Xmp.xmp.Label"));
          label != names.end ())
        fields.labels.insert (label - names.begin ());
      else if (const auto colors
               = xmp.findKey (Exiv2::XmpKey ("Xmp.darktable.colorlabels"));
               colors != xmp.end ())
        for (std::size_t i = 0; i < colors->count (); ++i)
          {
            const auto value = colors->toString (i);
            if (value.size () == 1 && value[0] >= '0' && value[0] <= '4')
              fields.labels.insert (value[0] - '0');
          }
    }
  catch (const Exiv2::Error &)
    {
    } // decoded formats such as PFM need not have an Exiv2 reader
  return fields;
}
}
