/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/export_metadata.h"

#include <algorithm>
#include <cmath>
#include <exiv2/exiv2.hpp>
#include <format>
#include <glib.h>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
void
_check_text (const std::string &value)
{
  if (!g_utf8_validate (value.data (), value.size (), nullptr)
      || std::ranges::any_of (
          value, [] (unsigned char c)
            { return c < 0x20 && c != '\n' && c != '\r' && c != '\t'; }))
    throw std::invalid_argument (_ ("invalid export metadata"));
}

void
_iptc (Exiv2::IptcData &data, const std::string &name, const std::string &text)
{
  Exiv2::Iptcdatum field{ Exiv2::IptcKey (name) };
  if (field.setValue (text) || data.add (field))
    throw std::invalid_argument (_ ("invalid IPTC field") + (": " + name));
}

void
_xmp (Exiv2::XmpData &data, const std::string &name, const std::string &text)
{
  _check_text (text);
  const Exiv2::XmpKey key (name);
  auto &field = data[name];
  const auto type = Exiv2::XmpProperties::propertyType (key);
  if (type == Exiv2::xmpSeq || type == Exiv2::xmpBag)
    {
      if (field.setValue (text))
        throw std::invalid_argument (_ ("invalid XMP array"));
    }
  else if (type == Exiv2::langAlt)
    {
      // Exiv2 parses a leading lang= or type= as instructions in read()
      Exiv2::LangAltValue value;
      value.value_["x-default"] = text;
      field.setValue (&value);
    }
  else
    {
      Exiv2::XmpTextValue value;
      value.value_ = text;
      field.setValue (&value);
    }
}

void
_location (Exiv2::XmpData &xmp, Exiv2::ExifData &exif, geo::point p)
{
  geo::encode (p);
  xmp["Xmp.exif.GPSVersionID"] = "2.2.0.0";
  exif["Exif.GPSInfo.GPSVersionID"] = "2 2 0 0";
  const auto coordinate = [&] (const std::string &axis, double value, char ref)
    {
      const auto degrees = int (std::abs (value));
      const auto fraction = std::abs (value) - degrees;
      const auto minutes = int (fraction * 60000000);
      xmp["Xmp.exif.GPS" + axis]
          = std::format ("{},{:.6f}{}", degrees, fraction * 60, ref);
      exif["Exif.GPSInfo.GPS" + axis + "Ref"] = std::string (1, ref);
      exif["Exif.GPSInfo.GPS" + axis]
          = std::format ("{}/1 {}/1000000 0/1", degrees, minutes);
    };
  coordinate ("Latitude", p.latitude, p.latitude < 0 ? 'S' : 'N');
  coordinate ("Longitude", p.longitude, p.longitude < 0 ? 'W' : 'E');
  if (p.elevation)
    {
      const auto units = std::floor (std::abs (*p.elevation) * 10);
      if (units > UINT32_MAX)
        throw std::invalid_argument (_ ("altitude outside EXIF range"));
      const auto ref = *p.elevation < 0 ? "1" : "0";
      const auto value = std::format ("{}/10", std::uint32_t (units));
      xmp["Xmp.exif.GPSAltitudeRef"] = ref;
      xmp["Xmp.exif.GPSAltitude"] = value;
      exif["Exif.GPSInfo.GPSAltitudeRef"] = ref;
      exif["Exif.GPSInfo.GPSAltitude"] = value;
    }
}

void
_descriptions (const export_metadata &m, Exiv2::XmpData &xmp,
               Exiv2::ExifData &exif, Exiv2::IptcData &iptc)
{
  auto authors = m.authors;
  for (const auto &[key, value] : m.text)
    {
      if (key == "artist")
        {
          authors.insert (authors.begin (), value);
          continue;
        }
      if (key == "title")
        {
          _xmp (xmp, "Xmp.dc.title", value);
          if (m.iptc)
            _iptc (iptc, "Iptc.Application2.ObjectName", value);
        }
      else if (key == "description")
        {
          _xmp (xmp, "Xmp.dc.description", value);
          if (m.iptc)
            _iptc (iptc, "Iptc.Application2.Caption", value);
          if (m.exif)
            {
              if (g_str_is_ascii (value.c_str ()))
                exif["Exif.Image.ImageDescription"] = value;
              else
                exif["Exif.Photo.UserComment"] = "charset=Unicode " + value;
            }
        }
      else if (key == "copyright")
        {
          _xmp (xmp, "Xmp.dc.rights", value);
          if (m.exif)
            exif["Exif.Image.Copyright"] = value;
          if (m.iptc)
            _iptc (iptc, "Iptc.Application2.Copyright", value);
        }
      else
        throw std::invalid_argument (_ ("invalid export metadata"));
    }
  for (const auto &author : authors)
    {
      _xmp (xmp, "Xmp.dc.creator", author);
      if (m.iptc)
        _iptc (iptc, "Iptc.Application2.Byline", author);
    }
  if (m.exif && !authors.empty ())
    exif["Exif.Image.Artist"] = authors.front ();
}

void
_custom (const export_metadata &m, bool embedded, Exiv2::XmpData &xmp,
         Exiv2::ExifData &exif, Exiv2::IptcData &iptc)
{
  for (const auto &[name, value] : m.custom)
    {
      _check_text (name);
      _check_text (value);
      if (name.starts_with ("Xmp.") && !name.starts_with ("Xmp.exif.GPS")
          && name != "Xmp.tiff.Orientation" && name != "Xmp.tiff.ImageWidth"
          && name != "Xmp.tiff.ImageLength"
          && name != "Xmp.exif.PixelXDimension"
          && name != "Xmp.exif.PixelYDimension")
        _xmp (xmp, name, value);
      else if (embedded && name.starts_with ("Iptc.Application2."))
        _iptc (iptc, name, value);
      else if (embedded
               && ((name.starts_with ("Exif.Image.")
                    && Exiv2::ExifKey (name).defaultTypeId ()
                           == Exiv2::asciiString)
                   || (name.starts_with ("Exif.Photo.")
                       && name != "Exif.Photo.PixelXDimension"
                       && name != "Exif.Photo.PixelYDimension")))
        {
          if (exif[name].setValue (value))
            throw std::invalid_argument (_ ("invalid EXIF field")
                                         + (": " + name));
        }
      else
        throw std::invalid_argument (_ ("invalid custom metadata field")
                                     + (": " + name));
    }
}

metadata_packets
_encode (const export_metadata &m, std::optional<pixel_rect> processed)
{
  // the XMP toolkit's lazy initialization is not thread safe
  static const bool ready = Exiv2::XmpParser::initialize ();
  if (!ready)
    throw std::runtime_error (_ ("XMP support is unavailable"));
  Exiv2::XmpData xmp;
  Exiv2::ExifData exif;
  Exiv2::IptcData iptc;
  _descriptions (m, xmp, exif, iptc);
  if (m.rating)
    {
      if (*m.rating < -1 || *m.rating > 5)
        throw std::invalid_argument (_ ("invalid rating"));
      xmp["Xmp.xmp.Rating"] = *m.rating;
      if (m.exif && *m.rating >= 0)
        exif["Exif.Image.Rating"] = std::uint16_t (*m.rating);
    }
  for (const auto &tag : m.flat_tags)
    {
      _xmp (xmp, "Xmp.dc.subject", tag);
      if (m.iptc)
        _iptc (iptc, "Iptc.Application2.Keywords", tag);
    }
  for (const auto &tag : m.hierarchical_tags)
    _xmp (xmp, "Xmp.lr.hierarchicalSubject", tag);
  _custom (m, processed.has_value (), xmp, exif, iptc);
  const bool include_exif = m.exif || !exif.empty ();
  if (m.location)
    _location (xmp, exif, *m.location);
  if (m.resolution && (*m.resolution < 72 || *m.resolution > 9600))
    throw std::invalid_argument (_ ("invalid print resolution"));
  metadata_packets packets;
  if (processed && include_exif)
    {
      exif["Exif.Image.Orientation"] = std::uint16_t (1);
      if (m.resolution)
        {
          exif["Exif.Image.XResolution"] = Exiv2::URational (*m.resolution, 1);
          exif["Exif.Image.YResolution"] = Exiv2::URational (*m.resolution, 1);
          exif["Exif.Image.ResolutionUnit"] = std::uint16_t (2);
        }
      exif["Exif.Photo.PixelXDimension"] = std::uint32_t (processed->width);
      exif["Exif.Photo.PixelYDimension"] = std::uint32_t (processed->height);
      // ExifParser::encode drops large fields to fit a JPEG marker.
      // leave container limits to the encoder so a selection is all or nothing
      Exiv2::MemIo buffer;
      Exiv2::IptcData no_iptc;
      Exiv2::XmpData no_xmp;
      Exiv2::TiffParser::encode (buffer, nullptr, 0, Exiv2::bigEndian, exif,
                                 no_iptc, no_xmp);
      const auto *begin = buffer.mmap ();
      packets.exif.assign (begin, begin + buffer.size ());
    }
  if (processed && !iptc.empty ())
    {
      iptc["Iptc.Envelope.CharacterSet"] = "\x1b%G";
      const auto bytes = Exiv2::IptcParser::encode (iptc);
      packets.iptc.assign (bytes.cbegin (), bytes.cend ());
    }
  if (!xmp.empty ())
    {
      if (processed)
        {
          xmp["Xmp.tiff.Orientation"] = 1;
          xmp["Xmp.exif.PixelXDimension"] = processed->width;
          xmp["Xmp.exif.PixelYDimension"] = processed->height;
        }
      if (Exiv2::XmpParser::encode (packets.xmp, xmp,
                                    Exiv2::XmpParser::useCompactFormat
                                        | Exiv2::XmpParser::omitPacketWrapper))
        throw std::runtime_error (_ ("cannot encode XMP"));
    }
  return packets;
}
}

std::span<const std::uint8_t>
metadata_packets::xmp_bytes () const
{
  return { reinterpret_cast<const std::uint8_t *> (xmp.data ()), xmp.size () };
}

std::string
metadata_packets::exif_app1 () const
{
  if (exif.empty ())
    return {};
  std::string bytes ("Exif\0\0", 6);
  bytes.append_range (exif);
  return bytes;
}

metadata_packets
encode_metadata (const export_metadata &selected, pixel_rect processed)
{
  processed.validate ();
  return _encode (selected, processed);
}

std::string
sidecar_packet (const export_metadata &selected)
{
  return _encode (selected, {}).xmp;
}
}
