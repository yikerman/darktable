/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/INPUT/fixtures.h"
#include <bit>
#include <vector>

namespace dt::cases
{
constexpr std::array<std::uint8_t, 36> fuji{ 1, 1, 0, 1, 1, 2, 1, 1, 2,
                                             1, 1, 0, 2, 0, 1, 0, 2, 1,
                                             1, 1, 2, 1, 1, 0, 1, 1, 0,
                                             1, 1, 2, 0, 2, 1, 2, 0, 1 };

inline std::vector<std::uint8_t>
post_gain (unsigned width, unsigned height)
{
  std::vector<std::uint8_t> raw;
  const auto word = [&] (std::uint32_t value)
    {
      for (int shift = 24; shift >= 0; shift -= 8)
        raw.push_back (value >> shift);
    };
  for (unsigned v : { 1u, 9u, 0x01030000u, 0u, 92u, 0u, 0u, height, width, 0u,
                      3u, 1u, 1u, 2u, 2u })
    word (v);
  for (double x : { 1., 1., 0., 0. })
    {
      const auto bits = std::bit_cast<std::uint64_t> (x);
      word (bits >> 32);
      word (bits);
    }
  word (1);
  for (float v : { 1.f, 2.f, 3.f, 4.f })
    word (std::bit_cast<std::uint32_t> (v));
  return raw;
}

inline void
write_mosaic (const std::filesystem::path &path, bool xtrans,
              bool gain = false)
{
  const auto file = create_tiff (path);
  auto *t = file.get ();
  const std::uint8_t version[]{ 1, 4, 0, 0 };
  const float neutral[]{ 1.f, 1.f, 1.f };
  const float matrix[]{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  const std::uint16_t n = xtrans ? 6 : 2;
  const std::uint16_t repeat[]{ n, n };
  const std::uint8_t bayer[]{ 0, 1, 1, 2 };
  const std::uint32_t width = 91, height = 83, left = 3, top = 1;
  const std::uint32_t active[]{ top, left, height - 1, width - 1 },
      white = 4095;
  TIFFSetField (t, TIFFTAG_DNGVERSION, version);
  TIFFSetField (t, TIFFTAG_UNIQUECAMERAMODEL, "test camera");
  TIFFSetField (t, TIFFTAG_ASSHOTNEUTRAL, 3, neutral);
  TIFFSetField (t, TIFFTAG_COLORMATRIX1, 9, matrix);
  TIFFSetField (t, TIFFTAG_CALIBRATIONILLUMINANT1, 21);
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, width);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, height);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 1);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 16);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_CFA);
  TIFFSetField (t, TIFFTAG_CFAREPEATPATTERNDIM, repeat);
  TIFFSetField (t, TIFFTAG_CFAPATTERN, n * n, xtrans ? fuji.data () : bayer);
  TIFFSetField (t, TIFFTAG_WHITELEVEL, 1, &white);
  TIFFSetField (t, TIFFTAG_ACTIVEAREA, active);
  if (gain)
    {
      const auto bytes = post_gain (active[3] - left, active[2] - top);
      static char label[] = "OpcodeList3";
      static const TIFFFieldInfo opcode{ TIFFTAG_OPCODELIST3,
                                         TIFF_VARIABLE2,
                                         TIFF_VARIABLE2,
                                         TIFF_UNDEFINED,
                                         FIELD_CUSTOM,
                                         1,
                                         1,
                                         label };
      if (!TIFFFindField (t, TIFFTAG_OPCODELIST3, TIFF_ANY))
        TIFFMergeFieldInfo (t, &opcode, 1);
      if (!TIFFSetField (t, TIFFTAG_OPCODELIST3, unsigned (bytes.size ()),
                         bytes.data ()))
        throw std::runtime_error ("cannot write gain map");
    }
  std::uint16_t row[width];
  for (unsigned y = 0; y < height; ++y)
    {
      for (unsigned x = 0; x < width; ++x)
        {
          const auto site = (y + n - top) % n * n + (x + 2 * n - left) % n;
          const auto color = xtrans ? fuji[site] : bayer[site];
          row[x] = 512 + 150 * color + x + 3 * y + (x > y ? 1300 : 0)
                   + (37 * x + 41 * y + 7 * x * y) % 67;
        }
      if (TIFFWriteScanline (t, row, y) < 0)
        throw std::runtime_error ("cannot write mosaic");
    }
}
}
