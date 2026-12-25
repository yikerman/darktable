/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/support/cases.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <tiffio.h>

namespace dt::cases
{
inline auto
create_tiff (const std::filesystem::path &path)
{
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFOpen (path.c_str (), "w"), TIFFClose);
  if (!file)
    throw std::runtime_error ("cannot create TIFF fixture");
  return file;
}

inline void
write_chart (const std::filesystem::path &path, int orientation = 1,
             bool alpha = true, std::span<const std::uint8_t> profile = {})
{
  const auto file = create_tiff (path);
  auto *t = file.get ();
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, chart_region.width);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, chart_region.height);
  TIFFSetField (t, TIFFTAG_ORIENTATION, orientation);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, alpha ? 4 : 3);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  if (alpha)
    {
      std::uint16_t extra = EXTRASAMPLE_UNASSALPHA;
      TIFFSetField (t, TIFFTAG_EXTRASAMPLES, 1, &extra);
    }
  if (!profile.empty ())
    TIFFSetField (t, TIFFTAG_ICCPROFILE, std::uint32_t (profile.size ()),
                  profile.data ());
  for (int y = 0; y < chart_region.height; ++y)
    {
      std::array<float, chart_region.width * 4> row;
      auto cursor = row.begin ();
      for (int x = 0; x < chart_region.width; ++x)
        cursor = std::copy_n (chart[y * chart_region.width + x].begin (),
                              alpha ? 4 : 3, cursor);
      if (TIFFWriteScanline (t, row.data (), y) < 0)
        throw std::runtime_error ("cannot write chart fixture");
    }
}

inline void
write_bayer (const std::filesystem::path &path, bool preview = false,
             std::array<float, 4> black = { 64, 64, 64, 64 })
{
  const auto file = create_tiff (path);
  auto *t = file.get ();
  const std::uint8_t version[]{ 1, 4, 0, 0 };
  const float neutral[]{ .5f, 1.f, .75f };
  const float matrix[]{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  TIFFSetField (t, TIFFTAG_DNGVERSION, version);
  TIFFSetField (t, TIFFTAG_UNIQUECAMERAMODEL, "test camera");
  TIFFSetField (t, TIFFTAG_BASELINEEXPOSURE, .25f);
  TIFFSetField (t, TIFFTAG_ASSHOTNEUTRAL, 3, neutral);
  TIFFSetField (t, TIFFTAG_COLORMATRIX1, 9, matrix);
  TIFFSetField (t, TIFFTAG_CALIBRATIONILLUMINANT1, 21);
  if (preview)
    {
      toff_t offsets[]{ 0 };
      TIFFSetField (t, TIFFTAG_SUBFILETYPE, FILETYPE_REDUCEDIMAGE);
      TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 2);
      TIFFSetField (t, TIFFTAG_IMAGELENGTH, 2);
      TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
      TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 8);
      TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
      TIFFSetField (t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG);
      TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR);
      TIFFSetField (t, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB);
      TIFFSetField (t, TIFFTAG_SUBIFD, 1, offsets);
      std::uint8_t row[]{ 128, 128, 128, 128, 128, 128 };
      if (TIFFWriteScanline (t, row, 0) < 0
          || TIFFWriteScanline (t, row, 1) < 0 || !TIFFWriteDirectory (t))
        throw std::runtime_error ("cannot write DNG preview");
    }

  const std::uint16_t repeat[]{ 2, 2 };
  const std::uint8_t pattern[]{ 2, 1, 1,
                                0 }; // BGGR at (1,1) of an RGGB sensor
  const std::uint32_t active[]{ 1, 1, 4, 6 }, white = sensor.white;
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, sensor.full.width);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, sensor.full.height);
  TIFFSetField (t, TIFFTAG_ORIENTATION, sensor.exif_orientation);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 1);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 16);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_CFA);
  TIFFSetField (t, TIFFTAG_CFAREPEATPATTERNDIM, repeat);
  TIFFSetField (t, TIFFTAG_CFAPATTERN, 4, pattern);
  TIFFSetField (t, TIFFTAG_BLACKLEVELREPEATDIM, repeat);
  TIFFSetField (t, TIFFTAG_BLACKLEVEL, 4, black.data ());
  TIFFSetField (t, TIFFTAG_WHITELEVEL, 1, &white);
  TIFFSetField (t, TIFFTAG_ACTIVEAREA, active);
  auto data = bayer;
  for (int y = 0; y < sensor.full.height; ++y)
    if (TIFFWriteScanline (t, data.data () + y * sensor.full.width, y) < 0)
      throw std::runtime_error ("cannot write Bayer fixture");
}
}
