/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"
#include "ops/crop/settings.h"
#include "runtime/focus.h"
#include "session/prepare_import.h"
#include "session/thumbnail.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <cstdio>
#include <exiv2/exiv2.hpp>
#include <fstream>
#include <jpeglib.h>

using namespace dt;

static void
_subject (const std::filesystem::path &path)
{
  const auto close = [] (FILE *stream) { std::fclose (stream); };
  std::unique_ptr<FILE, decltype (close)> file (
      std::fopen (path.c_str (), "wb"), close);
  if (!file)
    throw std::runtime_error ("cannot write subject");
  jpeg_compress_struct output{};
  jpeg_error_mgr errors;
  output.err = jpeg_std_error (&errors);
  jpeg_create_compress (&output);
  jpeg_stdio_dest (&output, file.get ());
  output.image_width = 256;
  output.image_height = 160;
  output.input_components = 3;
  output.in_color_space = JCS_RGB;
  jpeg_set_defaults (&output);
  jpeg_set_quality (&output, 100, true);
  jpeg_start_compress (&output, true);
  for (int y = 0; y < 160; ++y)
    {
      std::array<JSAMPLE, 256 * 3> line;
      // the blur averages opposite phases. A soft envelope avoids a second
      // sharp subject at the edge of the patch
      for (int x = 0; x < 256; ++x)
        {
          const auto strength = std::exp (
              -(std::pow (x - 192, 2) + std::pow (y - 80, 2)) / 200.);
          for (int c = 0; c < 3; ++c)
            line[3 * x + c]
                = std::round (128 + (x % 4 < 2 ? 105 : -105) * strength);
        }
      auto *scan = line.data ();
      jpeg_write_scanlines (&output, &scan, 1);
    }
  jpeg_finish_compress (&output);
  jpeg_destroy_compress (&output);
}

int
main ()
{
  cases::profile paths;
  const auto subject = paths.home / "subject.jpg",
             raw = paths.home / "camera.dng";
  const auto plain = paths.home / "plain.jpg";
  _subject (plain);
  std::filesystem::copy_file (plain, subject);
  {
    auto photo = Exiv2::ImageFactory::open (subject.string ());
    photo->readMetadata ();
    Exiv2::ExifThumb (photo->exifData ()).setJpegThumbnail (plain.string ());
    photo->writeMetadata ();
  }
  cases::write_bayer (raw, true);
  const auto bare = paths.home / "bare.dng";
  cases::write_bayer (bare);
  const auto portrait = paths.home / "portrait.dng";
  cases::write_bayer (portrait, true);
  {
    std::ifstream input (plain, std::ios::binary);
    std::vector<char> jpeg{ std::istreambuf_iterator<char> (input), {} };
    std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
        TIFFOpen (portrait.c_str (), "r+"), TIFFClose);
    auto *t = file.get ();
    TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 256);
    TIFFSetField (t, TIFFTAG_IMAGELENGTH, 160);
    TIFFSetField (t, TIFFTAG_ROWSPERSTRIP, 160);
    TIFFSetField (t, TIFFTAG_ORIENTATION, cases::sensor.exif_orientation);
    TIFFUnsetField (t, TIFFTAG_JPEGTABLES);
    if (TIFFWriteRawStrip (t, 0, jpeg.data (), jpeg.size ()) < 0
        || !TIFFRewriteDirectory (t))
      throw std::runtime_error ("cannot write focus preview");
  }
  catalog_store store (paths.database);
  edit_events events;
  import_photos (store, events,
                 std::array{ prepare_import (subject), prepare_import (raw),
                             prepare_import (bare), prepare_import (plain),
                             prepare_import (portrait) });
  browse_session b;
  b.refresh (store);
  const auto monitor = bind_target (
      { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  auto ticket = capture_thumbnail (store, b.page (0, 2), 0,
                                   thumbnail_kind::edited, 256, monitor);
  const auto near = [] (const auto &regions, double x, double y = .5)
    {
      return std::ranges::any_of (
          regions, [&] (const focus_region &r)
            { return std::abs (r.x - x) < .08 && std::abs (r.y - y) < .1; });
    };
  const auto original = render_thumbnail (ticket);
  if (!near (detect_focus (original.frame.pixels, false), .75))
    return 1;
  auto modified = std::make_shared<thumbnail_request> (*ticket);
  edit value = **ticket->root;
  value.stack.push_back (
      { instance_id{ 100 }, crop_settings{ .5f, 0, 1, 1 } });
  value.stack.push_back (
      { instance_id{ 101 }, blurs_settings{ .legacy_radius = 2 } });
  modified->root = cases::valid (value);
  modified->detect = true;
  const auto result = render_thumbnail (modified);
  if (result.frame.pixels.bounds ().width != 128)
    return 2;
  if (!near (result.regions, .5))
    return 3;
  if (!original.regions.empty ()
      || near (detect_focus (result.frame.pixels, false), .5))
    return 4;
  const auto mosaic = capture_thumbnail (
      store, b.page (0, 2), 1, thumbnail_kind::edited, 256, monitor, true);
  const auto sensor = render_thumbnail (mosaic);
  if (!sensor.regions.empty () || sensor.frame.pixels.bounds ().width < 2)
    return 5;
  const auto missing = capture_thumbnail (
      store, b.page (0, 3), 2, thumbnail_kind::edited, 256, monitor, true);
  if (!render_thumbnail (missing).regions.empty ())
    return 6;
  const auto without = capture_thumbnail (
      store, b.page (0, 4), 3, thumbnail_kind::edited, 256, monitor, true);
  if (!render_thumbnail (without).regions.empty ())
    return 7;
  // the camera preview already carries the quarter turn from EXIF
  const auto rotated = capture_thumbnail (
      store, b.page (0, 5), 4, thumbnail_kind::edited, 256, monitor, true);
  const auto focused = render_thumbnail (rotated);
  if (!near (focused.regions, .5, .75))
    return 8;
}
