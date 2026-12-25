/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/demosaic/settings.h"
#include "ops/temperature/settings.h"
#include "runtime/photo.h"
#include "runtime/tiles.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace dt;

static bool
_rejects (auto fn)
{
  try
    {
      fn ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

static bool
_near (float actual, float expected)
{
  return std::abs (actual - expected) < .00001f;
}

static int
_camera (const std::filesystem::path &dir)
{
  const auto canon = pinned_source::read (dir / "mire1.cr2").value ();
  const auto sony = pinned_source::read (dir / "hlrecovery.arw").value ();
  if (!DT_TEST_RAWSPEED && !DT_TEST_LIBRAW)
    {
      // a RAW container's RGB preview cannot stand in for an unsupported
      // sensor
      if (!_rejects ([&] { decode_source (canon); })
          || !_rejects ([&] { decode_source (sony); }))
        return 10;
      return 0;
    }
  constexpr auto backend
      = DT_TEST_RAWSPEED ? raw_backend::rawspeed : raw_backend::libraw;

  try
    {
      decode_source (canon, decode_quality::full, DT_COLORSPACE_LIN_REC709,
                     [] (std::size_t) { throw std::bad_alloc (); });
      return 11;
    }
  catch (const std::bad_alloc &)
    {
    }
  std::size_t reserved = 0;
  const auto decoded
      = decode_source (canon, decode_quality::full, DT_COLORSPACE_LIN_REC709,
                       [&] (std::size_t n) { reserved += n; });
  const auto &f = decoded.facts;
  // RawSpeed camera database: Canon EOS 40D, full sensor and active crop
  if (decoded.source != canon.id () || f.decoder != image_decoder::bayer
      || f.backend != backend || f.make != "Canon" || f.model != "EOS 40D"
      || f.exif_orientation != 1 || f.full != pixel_rect{ 0, 0, 3944, 2622 }
      || f.active != pixel_rect{ 30, 18, 3908, 2602 }
      || f.cfa.sites != std::array<std::uint8_t, 4>{ 0, 1, 1, 2 }
      || f.calibration_illuminant != 21 || !f.xyz_to_camera
      || !_near ((*f.xyz_to_camera)[0], .6071f) || !f.as_shot_neutral
      || !_near ((*f.as_shot_neutral)[0], 1024.f / 2166)
      || !_near ((*f.as_shot_neutral)[2], 1024.f / 1432))
    return 12;
  if (reserved < decoded.raw ().raw ()->size_in_bytes ()
      || decoded.raw ().bounds () != f.full)
    return 13;
  if (f.white != (DT_TEST_RAWSPEED ? 13600.f : 16224.f)
      || f.black[0] != (DT_TEST_RAWSPEED ? 1021.f : 1015.f))
    return 14;
  // direct, independent RawSpeed and LibRaw unpacks agree at these four sites
  const auto &plane = decoded.raw ();
  if (plane (100, 100) != 2814 || plane (101, 100) != 4825
      || plane (100, 101) != 4707 || plane (101, 101) != 3991)
    return 15;
  const auto preview = decode_source (canon, decode_quality::camera_preview);
  if (preview.source != canon.id ()
      || preview.facts.decoder != image_decoder::camera_jpeg
      || preview.facts.quality != decode_quality::camera_preview
      || preview.rgb ().bounds () != pixel_rect{ 0, 0, 1936, 1288 })
    return 16;

  const auto normalized = cases::normalized (decoded);
  if (!_near (normalized (100, 100),
              (2814.f - f.black[0]) / (f.white - f.black[0])))
    return 23;
  auto root = std::make_shared<const edit> (initial_edit (decoded));
  const auto &wb = root->stack.at (1).params.as<temperature_settings> ();
  if (!_near (wb.red, 2166.f / 1024) || !_near (wb.blue, 1432.f / 1024))
    return 24;
  revision_resources available;
  available.originals.emplace (canon.id (), canon);
  const auto bounds = photo_bounds (*root, decoded);
  const auto request = capture_request (root, available, { bounds });
  const auto result = evaluate_photo (request, decoded);
  if (result.pixels.bounds () != pixel_rect{ 0, 0, 3908, 2602 }
      || result.pixels (70, 82, 3) != 1)
    return 17;
  for (int c = 0; c < 3; ++c)
    if (!std::isfinite (result.pixels (70, 82, c)))
      return 18;
  if (plane (100, 100) != 2814)
    return 19;

  // the ARW has a TIFF signature and an RGB preview ahead of the raw subimage
  const auto arw = decode_source (sony);
  if (arw.facts.decoder != image_decoder::bayer || arw.facts.backend != backend
      || arw.facts.model != "DSC-RX100M3"
      || arw.facts.full != pixel_rect{ 0, 0, 5504, 3672 }
      || arw.facts.white != 15360 || arw.facts.black[0] != 800
      || arw.facts.active.width != (DT_TEST_RAWSPEED ? 5492 : 5496))
    return 20;
  auto sample = arw.raw ().crop ({ 100, 100, 2, 2 });
  if (sample (100, 100) < 10570 || sample (100, 100) > 10590)
    return 21;

  if (const auto fuji = pinned_source::read (dir / "mire1-xtrans.raf"))
    {
      const auto x = decode_source (*fuji);
      constexpr std::array<std::uint8_t, 36> sites{
        1, 1, 0, 1, 1, 2, 1, 1, 2, 1, 1, 0, 2, 0, 1, 0, 2, 1,
        1, 1, 2, 1, 1, 0, 1, 1, 0, 1, 1, 2, 0, 2, 1, 2, 0, 1
      };
      if (x.facts.decoder != image_decoder::xtrans || x.facts.xtrans != sites
          || x.facts.black[0] != 1022 || x.raw () (100, 100) != 1060)
        return 22;
      const auto root = std::make_shared<const edit> (initial_edit (x));
      if (root->input != input_kind::xtrans
          || root->stack[2].params.as<demosaic_settings> ().method
                 != reconstruction::markesteijn)
        return 25;
      available.originals.emplace (x.source, *fuji);
      const auto frame = photo_bounds (*root, x);
      const pixel_rect center{ frame.width / 2 - 20, frame.height / 2 - 20, 41,
                               41 };
      const auto request = capture_request (root, available, { center });
      const auto output
          = evaluate_tiled (request, x, memory_budget (std::size_t (1) << 30));
      if (output.pixels.bounds () != center
          || output.pixels (center.x + 20, center.y + 20, 3) != 1)
        return 26;
      for (int c = 0; c < 3; ++c)
        if (!std::isfinite (output.pixels (center.x + 20, center.y + 20, c)))
          return 27;
    }
  return 0;
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto chart = paths.home / "test.dng";
  cases::write_bayer (chart, true);
  const auto original = pinned_source::read (chart).value ();
  const auto decoded = decode_source (original);
  if (decoded.facts.decoder != image_decoder::bayer
      || decoded.facts.backend != raw_backend::tiff || decoded.facts.xtrans
      || decoded.raw () (1, 1) != 300)
    return 1;
  const auto jpeg = decode_source (original, decode_quality::camera_preview);
  if (jpeg.facts.decoder != image_decoder::camera_jpeg
      || jpeg.rgb ().bounds () != pixel_rect{ 0, 0, 2, 2 })
    return 2;
  return argc == 2 ? _camera (argv[1]) : 0;
}
