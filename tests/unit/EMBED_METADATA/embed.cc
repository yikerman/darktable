/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "session/edited_export.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <exiv2/exiv2.hpp>
#include <source_location>

using namespace dt;

static void
_require (bool condition,
          std::source_location where = std::source_location::current ())
{
  if (!condition)
    throw std::runtime_error ("embedded metadata check at line "
                              + std::to_string (where.line ()));
}

static void
_reject (const pinned_export &job)
{
  const auto before = pinned_source::read (job.output.path);
  try
    {
      validate_export (job);
      _require (false);
    }
  catch (const std::invalid_argument &)
    {
    }
  const auto result = deliver_file (job);
  _require (result.status == file_status::failed && !result.message.empty ()
            && before == pinned_source::read (job.output.path));
}

static void
_read (pinned_export job, bool iptc)
{
  const auto &path = job.output.path;
  const auto format = job.output.format;
  auto &selected = *job.output.selected_metadata;
  selected.iptc = iptc;
  if (iptc)
    selected.custom.emplace ("Iptc.Application2.City", "Zürich");
  for (bool gps : { false, true })
    {
      if (gps)
        selected.location = geo::point{ -12.5, 179.25, -3.5 };
      const auto result = deliver_file (job);
      if (result.status != file_status::delivered)
        throw std::runtime_error (path.string () + " " + result.message);
      const auto image = Exiv2::ImageFactory::open (path.string ());
      image->readMetadata ();
      if (format == export_format::tiff)
        _require (image->xmpData ().xmpPacket ().starts_with ("<x:xmpmeta"));
      auto &exif = image->exifData ();
      auto &xmp = image->xmpData ();
      _require (exif["Exif.Image.Artist"].toString () == "Zoë"
                && exif["Exif.Photo.ExposureTime"].toString () == "1/250"
                && exif["Exif.Image.Orientation"].toInt64 () == 1);
      _require (exif["Exif.Photo.UserComment"].toString ()
                == "charset=Unicode 冰");
      _require (exif.findKey (Exiv2::ExifKey ("Exif.Image.Make"))
                == exif.end ());
      if (format == export_format::tiff && !job.output.compression)
        _require (
            exif["Exif.Image.ImageWidth"].toInt64 () == 4
            && exif["Exif.Image.ImageLength"].toInt64 () == 2
            && exif.findKey (Exiv2::ExifKey ("Exif.Photo.PixelXDimension"))
                   == exif.end ());
      else
        _require (exif["Exif.Photo.PixelXDimension"].toInt64 () == 4
                  && exif["Exif.Photo.PixelYDimension"].toInt64 () == 2);
      _require (xmp["Xmp.tiff.Orientation"].toInt64 () == 1
                && xmp["Xmp.exif.PixelXDimension"].toInt64 () == 4
                && xmp["Xmp.exif.PixelYDimension"].toInt64 () == 2
                && xmp["Xmp.dc.title"].toString (0) == "雪 & sun"
                && xmp["Xmp.dc.subject"].toString (0) == "海鸥"
                && xmp["Xmp.lr.hierarchicalSubject"].toString (0)
                       == "birds|海鸥"
                && xmp["Xmp.photoshop.Credit"].toString () == "studio"
                && xmp["Xmp.xmp.Rating"].toInt64 () == 3);
      if (gps)
        _require (exif["Exif.GPSInfo.GPSLatitudeRef"].toString () == "S"
                  && exif["Exif.GPSInfo.GPSLatitude"].toFloat (1) == 30
                  && xmp["Xmp.exif.GPSLatitude"].toString ()
                         == "12,30.000000S");
      else
        _require (exif.findKey (Exiv2::ExifKey ("Exif.GPSInfo.GPSLatitude"))
                      == exif.end ()
                  && xmp.findKey (Exiv2::XmpKey ("Xmp.exif.GPSLatitude"))
                         == xmp.end ());
      if (iptc)
        _require (
            image->iptcData ()["Iptc.Application2.City"].toString ()
                == "Zürich"
            && image->iptcData ()["Iptc.Application2.Keywords"].toString ()
                   == "海鸥");
      else
        _require (image->iptcData ().empty ());
      if (format == export_format::tiff || format == export_format::jpeg
          || format == export_format::png)
        {
          const auto decoded
              = decode_source (pinned_source::read (path).value ());
          const auto type = job.request->delivery.settings.type;
          if (format == export_format::png)
            _require (!decoded.facts.embedded_profile
                      && decoded.facts.cicp == type);
          else
            _require (decoded.facts.embedded_profile == builtin_icc (type));
        }
    }
}

int
main ()
{
  cases::profile profile;
  const auto input = profile.home / "original.tif";
  cases::write_chart (input);
  {
    std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
        TIFFOpen (input.c_str (), "r+"), TIFFClose);
    _require (file
              && TIFFSetField (file.get (), TIFFTAG_MAKE, "private camera")
              && TIFFRewriteDirectory (file.get ()));
  }
  const auto source = pinned_source::read (input).value ();
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit photo{};
  photo.source = source.id ();
  photo.working = DT_COLORSPACE_LIN_REC709;
  const export_metadata selected{
    .text = { { "title", "雪 & sun" }, { "description", "冰" } },
    .authors = { "Zoë" },
    .rating = 3,
    .flat_tags = { "海鸥" },
    .hierarchical_tags = { "birds|海鸥" },
    .custom = { { "Xmp.photoshop.Credit", "studio" },
                { "Exif.Photo.ExposureTime", "1/250" } },
    .exif = true
  };
  const auto make =
      [&] (export_format format, std::string name, precision depth,
           dt_colorspaces_color_profile_type_t type = DT_COLORSPACE_LIN_REC709)
    {
      photo.output.type = type;
      render_options options{ { 0, 0, 4, 2 } };
      options.depth = depth;
      if (type == DT_COLORSPACE_XYZ)
        options.format = { color_model::xyz, channel_role::alpha };
      export_output output{ profile.output / name, format,
                            collision_policy::replace };
      output.discard_alpha
          = format == export_format::jpeg || format == export_format::j2k
            || format == export_format::pfm || format == export_format::ppm;
      output.selected_metadata = selected;
      return pin_export (cases::valid (photo), resources, options, output);
    };
  const metadata_support full{ .xmp = true, .exif = true, .iptc = true };
  for (auto format : { export_format::jpeg, export_format::png,
                       export_format::tiff, export_format::j2k })
    _require (supported_metadata (format)
              == (format_available (format) ? full : metadata_support{}));
  for (auto format :
       { export_format::copy, export_format::ppm, export_format::pfm })
    _require (supported_metadata (format) == metadata_support{});
  _read (
      make (export_format::png, "xyz.png", precision::u16, DT_COLORSPACE_XYZ),
      true);
  _read (
      make (export_format::jpeg, "xyz.jpg", precision::u8, DT_COLORSPACE_XYZ),
      true);
  _read (
      make (export_format::tiff, "xyz.tif", precision::f32, DT_COLORSPACE_XYZ),
      true);
  auto hdr = make (export_format::tiff, "pq.tif", precision::u16,
                   DT_COLORSPACE_PQ_REC2020);
  hdr.output.compression = 6;
  _read (hdr, true);
  auto bare = make (export_format::tiff, "binary.tif", precision::u16);
  bare.output.selected_metadata
      = export_metadata{ .custom
                         = { { "Iptc.Application2.City", "Zürich" } } };
  _require (deliver_file (bare).status == file_status::delivered);
  const auto binary = Exiv2::ImageFactory::open (bare.output.path.string ());
  binary->readMetadata ();
  _require (binary->iptcData ()["Iptc.Application2.City"].toString ()
                == "Zürich"
            && binary->xmpData ().empty ());
  if (format_available (export_format::j2k))
    _read (make (export_format::j2k, "test.jp2", precision::u12), true);
  if (format_available (export_format::webp))
    _read (make (export_format::webp, "test.webp", precision::u8), false);
  _reject (make (export_format::ppm, "fail.ppm", precision::u16,
                 DT_COLORSPACE_REC709));
  _reject (make (export_format::pfm, "fail.pfm", precision::f32));
  _reject (make (export_format::copy, "fail.tif", precision::f32));
  if (format_available (export_format::pdf))
    _reject (make (export_format::pdf, "fail.pdf", precision::u8));
  for (auto format :
       { export_format::avif, export_format::heif, export_format::jxl,
         export_format::webp, export_format::exr, export_format::xcf,
         export_format::pdf })
    if (format_available (format))
      {
        const auto support = supported_metadata (format);
        _require (support.xmp && !support.iptc
                  && support.exif == (format != export_format::pdf));
        auto job = make (format, "xyz.png",
                         format == export_format::exr ? precision::f32
                                                      : precision::u8);
        job.output.selected_metadata
            = export_metadata{ .custom
                               = { { "Iptc.Application2.City", "Zürich" } } };
        _reject (job);
        job.output.selected_metadata = export_metadata{ .iptc = true };
        _reject (job);
      }
}
