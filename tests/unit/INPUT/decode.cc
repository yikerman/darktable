/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <lcms2.h>
#include <vector>

using namespace dt;

static bool
_rejects (auto call)
{
  try
    {
      call ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

static std::vector<std::uint8_t>
_srgb ()
{
  const std::unique_ptr<void, decltype (&cmsCloseProfile)> profile (
      cmsCreate_sRGBProfile (), cmsCloseProfile);
  cmsUInt32Number n = 0;
  cmsSaveProfileToMem (profile.get (), nullptr, &n);
  std::vector<std::uint8_t> bytes (n);
  if (!cmsSaveProfileToMem (profile.get (), bytes.data (), &n))
    throw std::runtime_error ("cannot write ICC");
  return bytes;
}

int
main ()
{
  const cases::profile paths;
  const auto file = paths.output / "frame.tif";
  cases::write_chart (file);
  const auto pinned = pinned_source::read (file).value ();
  cases::write_chart (file, 6, false);
  const auto rec709 = [] (const pinned_source &source)
    {
      return decode_source (source, decode_quality::full,
                            DT_COLORSPACE_LIN_REC709);
    };
  const auto first = rec709 (pinned);
  if (first.source != pinned.id ()
      || first.facts.working != DT_COLORSPACE_LIN_REC709
      || first.facts.decoder != image_decoder::tiff
      || first.rgb ().bounds () != pixel_rect{ 0, 0, 5, 3 })
    return 1;

  const auto rotated = rec709 (pinned_source::read (file).value ());
  if (rotated.source == pinned.id ()
      || rotated.rgb ().bounds () != pixel_rect{ 0, 0, 3, 5 })
    return 2;
  for (int y = 0; y < 3; ++y)
    for (int x = 0; x < 5; ++x)
      for (int c = 0; c < 4; ++c)
        {
          const auto v = cases::chart[5 * y + x][c];
          if (first.rgb () (x, y, c) != v
              || rotated.rgb () (2 - y, x, c) != (c < 3 ? v : 1.f))
            return 3;
        }

  const auto linear = linear_icc (DT_COLORSPACE_LIN_REC709);
  cases::write_chart (file, 1, true, linear.bytes ());
  const auto tagged = rec709 (pinned_source::read (file).value ());
  if (tagged.facts.embedded_profile->id () != linear.id ()
      || tagged.rgb () (0, 0, 1) != -.25f)
    return 4;
  cases::write_chart (file, 1, true, _srgb ());
  const auto encoded = rec709 (pinned_source::read (file).value ());
  if (std::abs (encoded.rgb () (3, 0, 0) - .214041f) > .0001f
      || encoded.rgb () (3, 0, 3) != .875f)
    return 5;
  const auto wide = decode_source (pinned);
  if (std::abs (wide.rgb () (0, 1, 0) - .6274f) > .001f
      || wide.rgb () (0, 1, 3) != .25f)
    return 6;

  cases::write_bayer (file);
  const auto bayer = pinned_source::read (file).value ();
  const auto sensor = decode_source (bayer);
  const auto &facts = sensor.facts;
  if (facts.full != pixel_rect{ 0, 0, 6, 4 }
      || facts.active != pixel_rect{ 1, 1, 5, 3 }
      || facts.exif_orientation != 6 || facts.decoder != image_decoder::bayer
      || facts.cfa != bayer_pattern{ { 0, 1, 1, 2 } } || facts.black[3] != 64
      || facts.white != 1023)
    return 7;
  if (facts.model != "test camera" || facts.baseline_exposure != .25f
      || facts.as_shot_neutral.value ()[0] != .5f
      || facts.xyz_to_camera.value ()[8] != 1.f)
    return 8;
  if (sensor.raw () (1, 1) != 300 || sensor.raw () (1, 2) != 103
      || sensor.raw () (4, 2) != 1023 || facts.cfa.at (1, 1) != 2
      || facts.cfa.at (1, 2) != 1)
    return 9;
  if (!_rejects ([&]
                   { decode_source (bayer, decode_quality::camera_preview); }))
    return 10;

  cases::write_bayer (file, true, { 65, 66, 67, 68 });
  const auto camera = pinned_source::read (file).value ();
  const auto raw = decode_source (camera);
  const auto jpeg = decode_source (camera, decode_quality::camera_preview);
  if (raw.facts.black != std::array<float, 4>{ 68, 67, 66, 65 }
      || raw.facts.model != facts.model || raw.raw () (1, 1) != 300
      || raw.source != jpeg.source)
    return 11;
  if (jpeg.facts.quality != decode_quality::camera_preview
      || jpeg.facts.decoder != image_decoder::camera_jpeg
      || jpeg.rgb ().bounds () != pixel_rect{ 0, 0, 2, 2 }
      || std::abs (jpeg.rgb () (0, 0, 0) - .21586f) > .001f
      || jpeg.rgb () (0, 0, 3) != 1.f)
    return 12;
  if (!_rejects (
          [&]
            {
              decode_source (
                  pinned_source (std::array<std::uint8_t, 3>{ 1, 2, 3 }));
            }))
    return 13;

  {
    const auto t = cases::create_tiff (file);
    TIFFSetField (t.get (), TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField (t.get (), TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField (t.get (), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (t.get (), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField (t.get (), TIFFTAG_BITSPERSAMPLE, 16);
    TIFFSetField (t.get (), TIFFTAG_SAMPLESPERPIXEL, 3);
    std::uint16_t row[]{ 65535, 0, 32768 };
    if (TIFFWriteScanline (t.get (), row, 0) < 0
        || !TIFFWriteDirectory (t.get ()))
      return 14;
    TIFFCreateEXIFDirectory (t.get ());
    toff_t offset;
    if (!TIFFSetField (t.get (), EXIFTAG_EXPOSUREBIASVALUE, -.5)
        || !TIFFWriteCustomDirectory (t.get (), &offset)
        || !TIFFSetDirectory (t.get (), 0)
        || !TIFFSetField (t.get (), TIFFTAG_EXIFIFD, offset)
        || !TIFFRewriteDirectory (t.get ()))
      return 15;
  }
  const auto integer = rec709 (pinned_source::read (file).value ());
  if (integer.facts.camera_bias != -.5f
      || std::abs (integer.rgb () (0, 0, 2) - .21405f) > .0001f
      || integer.rgb () (0, 0, 3) != 1)
    return 16;
}
