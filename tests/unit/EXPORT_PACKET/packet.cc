/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/sidecar.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <exiv2/exiv2.hpp>
#include <fstream>
#include <source_location>

using namespace dt;
namespace fs = std::filesystem;

static void
_require (bool condition,
          std::source_location where = std::source_location::current ())
{
  if (!condition)
    throw std::runtime_error ("metadata check at line "
                              + std::to_string (where.line ()));
}

static Exiv2::XmpData
_read (const fs::path &file)
{
  const auto image = Exiv2::ImageFactory::open (file.string ());
  image->readMetadata ();
  return image->xmpData ();
}

static void
_descriptions (Exiv2::XmpData data)
{
  _require (data["Xmp.dc.title"].toString (0) == "霜 & 雪 <1>");
  _require (data["Xmp.dc.rights"].toString (0) == "© 2026");
  _require (data["Xmp.dc.description"].toString (0) == "lang=fr 早晨");
  _require (data["Xmp.dc.creator"].count () == 2
            && data["Xmp.dc.creator"].toString (0) == "王, 李"
            && data["Xmp.dc.creator"].toString (1) == "Åsa");
  _require (data["Xmp.xmp.Rating"].toInt64 () == 4);
  _require (data["Xmp.dc.subject"].count () == 3
            && data["Xmp.dc.subject"].toString (0) == "birds"
            && data["Xmp.dc.subject"].toString (1) == "gull"
            && data["Xmp.dc.subject"].toString (2) == "海鸥");
  _require (data["Xmp.lr.hierarchicalSubject"].toString (0) == "birds|gull");
  _require (data["Xmp.photoshop.Credit"].toString () == "studio & co");
  _require (data.findKey (Exiv2::XmpKey ("Xmp.exif.GPSLatitude"))
            == data.end ());
}

static void
_binary (export_metadata selected)
{
  selected.exif = selected.iptc = true;
  selected.custom.emplace ("Exif.Image.Make", "camera");
  selected.custom.emplace ("Exif.Photo.ExposureTime", "1/250");
  selected.custom.emplace ("Iptc.Application2.City", "München");
  const pixel_rect processed{ 7, 8, 640, 480 };
  const auto packets = encode_metadata (selected, processed);
  Exiv2::ExifData exif;
  _require (Exiv2::ExifParser::decode (exif, packets.exif.data (),
                                       packets.exif.size ())
            == Exiv2::bigEndian);
  _require (exif["Exif.Image.Orientation"].toInt64 () == 1
            && exif["Exif.Photo.PixelXDimension"].toInt64 () == 640
            && exif["Exif.Photo.PixelYDimension"].toInt64 () == 480);
  _require (exif["Exif.Image.Artist"].toString () == "王, 李"
            && exif["Exif.Image.Make"].toString () == "camera"
            && exif["Exif.Image.Rating"].toInt64 () == 4
            && exif["Exif.Photo.ExposureTime"].toString () == "1/250");
  _require (exif["Exif.Photo.UserComment"].toString ()
            == "charset=Unicode lang=fr 早晨");
  _require (exif.findKey (Exiv2::ExifKey ("Exif.GPSInfo.GPSLatitude"))
            == exif.end ());
  Exiv2::IptcData iptc;
  _require (!Exiv2::IptcParser::decode (iptc, packets.iptc.data (),
                                        packets.iptc.size ()));
  _require (iptc["Iptc.Application2.City"].toString () == "München"
            && iptc["Iptc.Application2.Caption"].toString () == "lang=fr 早晨"
            && iptc["Iptc.Envelope.CharacterSet"].toString () == "\x1b%G");
  std::vector<std::string> authors, tags;
  for (const auto &field : iptc)
    if (field.key () == "Iptc.Application2.Byline")
      authors.push_back (field.toString ());
    else if (field.key () == "Iptc.Application2.Keywords")
      tags.push_back (field.toString ());
  _require (authors == selected.authors
            && tags == std::vector<std::string>{ "birds", "gull", "海鸥" });

  selected.location = geo::point{ -12.5, 179.25, -3.5 };
  const auto located = encode_metadata (selected, processed);
  Exiv2::XmpData xmp;
  _require (!Exiv2::XmpParser::decode (xmp, located.xmp));
  _require (xmp["Xmp.exif.GPSLatitude"].toString () == "12,30.000000S"
            && xmp["Xmp.exif.GPSLongitude"].toString () == "179,15.000000E"
            && xmp["Xmp.exif.GPSAltitude"].toString () == "35/10"
            && xmp["Xmp.exif.GPSAltitudeRef"].toInt64 () == 1);
  Exiv2::ExifData gps;
  Exiv2::ExifParser::decode (gps, located.exif.data (), located.exif.size ());
  _require (gps["Exif.GPSInfo.GPSLatitudeRef"].toString () == "S"
            && gps["Exif.GPSInfo.GPSLatitude"].toFloat (1) == 30
            && gps["Exif.GPSInfo.GPSLongitude"].toFloat (1) == 15
            && gps["Exif.GPSInfo.GPSAltitudeRef"].toInt64 () == 1
            && gps["Exif.GPSInfo.GPSAltitude"].toFloat () == 3.5f);
}

static void
_sidecar (const fs::path &original, export_metadata selected)
{
  const auto path = original.string () + ".xmp";
  std::stop_source canceled;
  canceled.request_stop ();
  try
    {
      write_sidecar (original, selected, canceled.get_token ());
      _require (false);
    }
  catch (const job_canceled &)
    {
    }
  std::stop_source during;
  try
    {
      detail::publish_file (path, during.get_token (),
                            [&] (int) { during.request_stop (); });
      _require (false);
    }
  catch (const job_canceled &)
    {
    }
  _require (!fs::exists (path));
  const auto result = write_sidecar (original, selected);
  _require (result.status == file_status::delivered && result.message.empty ()
            && result.content == pinned_source::read (path)->id ());
  const auto xmp = _read (path);
  _descriptions (xmp);
  _require (xmp.findKey (Exiv2::XmpKey ("Xmp.tiff.Orientation")) == xmp.end ()
            && xmp.findKey (Exiv2::XmpKey ("Xmp.exif.PixelXDimension"))
                   == xmp.end ());
  std::ofstream (path)
      << R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description xmlns:other="urn:other" other:key="keep"/></rdf:RDF></x:xmpmeta>)";
  const auto before = pinned_source::read (path);
  const auto refused = write_sidecar (original, selected);
  _require (refused.status == file_status::skipped && !refused.message.empty ()
            && before == pinned_source::read (path));
  selected.text["title"] = std::string ("one\0two", 7);
  _require (write_sidecar (original, selected).status == file_status::failed
            && before == pinned_source::read (path));
}

static void
_embedded (const fs::path &original, const export_metadata &selected)
{
  const auto source = pinned_source::read (original).value ();
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.source = source.id ();
  image.output.type = DT_COLORSPACE_LIN_REC709;
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  render_options options{ { 0, 0, 4, 2 } };
  options.depth = precision::u8;
  export_output output{ original.parent_path () / "processed.jpg",
                        export_format::jpeg };
  output.discard_alpha = true;
  output.selected_metadata = selected;
  output.selected_metadata->exif = output.selected_metadata->iptc = true;
  const auto target
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  auto job
      = pin_export (cases::valid (image), resources, options, output, target);
  _require (deliver_file (job).status == file_status::delivered);
  const auto file = Exiv2::ImageFactory::open (output.path.string ());
  file->readMetadata ();
  _require (file->exifData ()["Exif.Photo.PixelXDimension"].toInt64 () == 4
            && file->exifData ()["Exif.Photo.PixelYDimension"].toInt64 () == 2
            && file->exifData ()["Exif.Image.Orientation"].toInt64 () == 1);
  _require (file->iptcData ()["Iptc.Application2.ObjectName"].toString ()
            == "霜 & 雪 <1>");
  auto data = file->xmpData ();
  _descriptions (data);
  _require (data["Xmp.tiff.Orientation"].toInt64 () == 1
            && data["Xmp.exif.PixelXDimension"].toInt64 () == 4
            && data["Xmp.exif.PixelYDimension"].toInt64 () == 2);
  _require (file->exifData ().findKey (Exiv2::ExifKey ("Exif.Image.Make"))
            == file->exifData ().end ());

  const auto before = pinned_source::read (output.path);
  job.output.collision = collision_policy::replace;
  const auto rejected = [&]
    {
      try
        {
          validate_export (job);
          _require (false);
        }
      catch (const std::invalid_argument &)
        {
        }
      _require (deliver_file (job).status == file_status::failed
                && before == pinned_source::read (output.path));
    };
  job.output.metadata["title"] = "ambiguous";
  rejected ();
  job.output.metadata.clear ();
  job.output.selected_metadata = export_metadata{ .rating = 6 };
  rejected ();
  job.output.selected_metadata
      = export_metadata{ .custom = { { "Xmp.exif.GPSLatitude", "12,30S" } } };
  rejected ();
  job.output.selected_metadata
      = export_metadata{ .custom
                         = { { "Exif.Photo.PixelYDimension", "9999" } } };
  rejected ();
  job.output.selected_metadata
      = export_metadata{ .text = { { "title", std::string (65534, 'a') } } };
  rejected ();
  job.output.selected_metadata = export_metadata{
    .custom = { { "Exif.Image.Make", std::string (65534, 'c') } }
  };
  rejected ();
  job.output.selected_metadata = export_metadata{
    .custom = { { "Iptc.Application2.Caption", std::string (65534, 'c') } }
  };
  rejected ();
  job.output.selected_metadata = export_metadata{ .rating = -1 };
  job.output.format = export_format::copy;
  rejected ();
  job.output.format = export_format::jpeg;
  _require (deliver_file (job).status == file_status::delivered);
  _require (_read (output.path)["Xmp.xmp.Rating"].toInt64 () == -1);
}

int
main ()
{
  cases::profile paths;
  const auto original = paths.output / "original.tif";
  cases::write_chart (original);
  {
    std::unique_ptr<TIFF, decltype (&TIFFClose)> t (
        TIFFOpen (original.c_str (), "r+"), TIFFClose);
    _require (t && TIFFSetField (t.get (), TIFFTAG_MAKE, "private camera")
              && TIFFRewriteDirectory (t.get ()));
  }
  const auto source = pinned_source::read (original);
  const export_metadata selected{
    .text = { { "title", "霜 & 雪 <1>" },
              { "copyright", "© 2026" },
              { "description", "lang=fr 早晨" } },
    .authors = { "王, 李", "Åsa" },
    .rating = 4,
    .flat_tags = { "birds", "gull", "海鸥" },
    .hierarchical_tags = { "birds|gull" },
    .custom = { { "Xmp.photoshop.Credit", "studio & co" } }
  };
  _require (encode_metadata ({}, { 0, 0, 1, 1 }) == metadata_packets{});
  _require (sidecar_packet ({ .custom = { { "Xmp.photoshop.Credit",
                                            "type=Bag studio & co" } } })
                .contains ("type=Bag studio &amp; co"));
  const auto location
      = encode_metadata ({ .location = geo::point{ 0, 0 } }, { 0, 0, 1, 1 });
  _require (location.exif.empty () && location.xmp.contains ("GPSLatitude"));
  _binary (selected);
  _sidecar (original, selected);
  _embedded (original, selected);
  _require (source == pinned_source::read (original));
  for (const auto &entry : fs::directory_iterator (paths.output))
    _require (
        !entry.path ().filename ().string ().starts_with (".darktable-"));
}
