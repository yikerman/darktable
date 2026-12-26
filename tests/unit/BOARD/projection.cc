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

using namespace dt;

static void
_subject (const std::filesystem::path &path)
{
  auto file = cases::create_tiff (path);
  auto *t = file.get ();
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 256);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, 160);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  for (int y = 0; y < 160; ++y)
    {
      std::array<float, 256 * 3> line;
      line.fill (.5f);
      // the blur averages opposite phases. A soft envelope avoids a second
      // sharp subject at the edge of the patch
      for (int x = 0; x < 256; ++x)
        {
          const auto strength = std::exp (
              -(std::pow (x - 192, 2) + std::pow (y - 80, 2)) / 200.);
          for (int c = 0; c < 3; ++c)
            line[3 * x + c] += (x % 4 < 2 ? .42f : -.42f) * strength;
        }
      if (TIFFWriteScanline (t, line.data (), y) < 0)
        throw std::runtime_error ("cannot write subject");
    }
}

int
main ()
{
  cases::profile paths;
  const auto subject = paths.home / "subject.tif",
             raw = paths.home / "camera.dng";
  _subject (subject);
  cases::write_bayer (raw, true);
  const auto bare = paths.home / "bare.dng";
  cases::write_bayer (bare);
  catalog_store store (paths.database);
  edit_events events;
  import_photos (store, events,
                 std::array{ prepare_import (subject), prepare_import (raw),
                             prepare_import (bare) });
  browse_session b;
  b.refresh (store);
  const auto monitor = bind_target (
      { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  auto ticket = capture_thumbnail (store, b.page (0, 2), 0,
                                   thumbnail_kind::edited, 256, monitor);
  const auto near = [] (const auto &regions, double x)
    {
      return std::ranges::any_of (
          regions, [&] (const focus_region &r)
            { return std::abs (r.x - x) < .08 && std::abs (r.y - .5) < .1; });
    };
  const auto original = render_thumbnail (ticket);
  if (!near (detect_focus (original.frame.pixels, false), .75))
    return 1;
  auto modified = std::make_shared<thumbnail_request> (*ticket);
  edit value = **ticket->root;
  value.stack.push_back (
      { instance_id{ 100 }, crop_settings{ .5f, 0, 1, 1 } });
  value.stack.push_back ({ instance_id{ 101 }, blurs_settings{ 2 } });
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
}
