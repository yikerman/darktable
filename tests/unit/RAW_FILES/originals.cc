/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/raw.h"
#include "codecs/input.h"
#include "ops/demosaic/settings.h"
#include "runtime/analysis.h"
#include "runtime/photo.h"
#include "runtime/tiles.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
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

static bool
_canon_levels (const decoded_image &decoded, raw_backend backend)
{
  // mire1.cr2, RawSpeed 504d603b following imageio_rawspeed.cc:248-261
  // at 568e41788a, and an independent LibRaw unpack
  const bool rawspeed = backend == raw_backend::rawspeed;
  const auto black = rawspeed ? std::array{ 1030.f, 1030.f, 1026.f, 1026.f }
                              : std::array{ 1015.f, 1016.f, 1015.f, 1015.f };
  const float white = rawspeed ? 13600 : 16224;
  const auto &f = decoded.facts;
  if (f.backend != backend || f.black != black || f.white != white)
    return false;
  constexpr std::array codes{ 2814, 4825, 4707, 3991 };
  const auto normalized = cases::normalized (decoded);
  for (int i = 0; i < 4; ++i)
    {
      const int x = 100 + i % 2, y = 100 + i / 2;
      if (decoded.raw () (x, y) != codes[i]
          || !_near (normalized (x, y),
                     (codes[i] - black[i]) / (white - black[i])))
        return false;
    }
  const auto histogram = analyze_raw (decoded);
  const float mean = rawspeed ? 1028 : 1015;
  // the lower median of the active codes in an independent unpack
  const float ev = -2 - std::log2 ((2535 - mean) / (white - mean));
  return histogram.black == mean && histogram.white == white
         && histogram.domain == f.active
         && _near (deflicker_ev (histogram, 50, -2), ev);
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
      || !f.xyz_to_camera || !_near ((*f.xyz_to_camera)[0], .6071f)
      || !f.as_shot_neutral || !_near ((*f.as_shot_neutral)[0], 1024.f / 2166)
      || !_near ((*f.as_shot_neutral)[2], 1024.f / 1432))
    return 12;
  if (reserved < decoded.raw ().raw ()->size_in_bytes ()
      || decoded.raw ().bounds () != f.full)
    return 13;
  if (!_canon_levels (decoded, backend))
    return 14;
#if DT_TEST_RAWSPEED && DT_TEST_LIBRAW
  input_facts libraw{};
  libraw.decoder = image_decoder::bayer;
  if (!_canon_levels (
          decode_libraw ({ canon, decode_quality::full, {}, {} }, libraw),
          raw_backend::libraw))
    return 15;
#endif
  const auto preview = decode_source (canon, decode_quality::camera_preview);
  if (preview.source != canon.id ()
      || preview.facts.decoder != image_decoder::camera_jpeg
      || preview.facts.quality != decode_quality::camera_preview
      || preview.rgb ().bounds () != pixel_rect{ 0, 0, 1936, 1288 })
    return 16;

  auto root = initial_edit (decoded);
  const auto &neutral = decoded.facts.as_shot_neutral.value ();
  if (!_near (1 / neutral[0], 2166.f / 1024)
      || !_near (1 / neutral[2], 1432.f / 1024))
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
  if (decoded.raw () (100, 100) != 2814)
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
      const auto root = initial_edit (x);
      if (root->input.kind != input_kind::xtrans
          || cases::step<demosaic_settings> (*root)
                     .params.as<demosaic_settings> ()
                     .method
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
