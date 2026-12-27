/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"

namespace dt::cases
{
inline void
write_opcode (TIFF *t, ttag_t list, const std::vector<std::uint8_t> &bytes)
{
  static char label[] = "OpcodeList";
  const TIFFFieldInfo opcode{
    list, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_UNDEFINED, FIELD_CUSTOM, 1,
    1,    label
  };
  if (!TIFFFindField (t, list, TIFF_ANY))
    TIFFMergeFieldInfo (t, &opcode, 1);
  if (!TIFFSetField (t, list, unsigned (bytes.size ()), bytes.data ()))
    throw std::runtime_error ("cannot write gain map");
}

inline void
flat_field (TIFF *t, std::initializer_list<int> phases)
{
  std::vector<std::uint8_t> bytes{ 0, 0, 0, std::uint8_t (phases.size ()) };
  const bool single = phases.size () == 1;
  for (const auto phase : phases)
    {
      auto map = post_gain (sensor_width, sensor_height);
      map[23] = phase / 2;
      map[27] = phase % 2;
      map[43] = 1;
      map[47] = map[51] = single ? 1 : 2;
      for (int point = 0; point < 4; ++point)
        {
          const auto v
              = std::bit_cast<std::uint32_t> (float (1 + point + phase));
          for (int i = 0; i < 4; ++i)
            map[96 + 4 * point + i] = std::uint8_t (v >> (24 - 8 * i));
        }
      bytes.insert (bytes.end (), map.begin () + 4, map.end ());
    }
  write_opcode (t, TIFFTAG_OPCODELIST2, bytes);
}

inline void
write_linear (const std::filesystem::path &path, int bits = 16)
{
  const auto file = create_tiff (path);
  auto *t = file.get ();
  constexpr std::array<std::uint8_t, 4> version{ 1, 4, 0, 0 };
  constexpr std::array<float, 3> bias{ 64, 128, 192 };
  constexpr std::uint32_t white = 4096;
  TIFFSetField (t, TIFFTAG_DNGVERSION, version.data ());
  TIFFSetField (t, TIFFTAG_MAKE, "test");
  TIFFSetField (t, TIFFTAG_MODEL, "linear camera");
  TIFFSetField (t, TIFFTAG_UNIQUECAMERAMODEL, "linear camera");
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, sensor_width);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, sensor_height);
  TIFFSetField (t, TIFFTAG_ORIENTATION, 6);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, bits);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT,
                bits == 16 ? SAMPLEFORMAT_UINT : SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, 34892);
  TIFFSetField (t, TIFFTAG_ACTIVEAREA, sensor_active);
  TIFFSetField (t, TIFFTAG_WHITELEVEL, 1, &white);
  TIFFSetField (t, TIFFTAG_BLACKLEVEL, 3, bias.data ());
  write_opcode (t, TIFFTAG_OPCODELIST3, post_gain (87, 81));
  for (int y = 0; y < sensor_height; ++y)
    {
      std::vector<std::uint8_t> row;
      for (int i = 0; i < sensor_width * 3; ++i)
        {
          const int code = 1000 + i + 2 * y;
          if (bits == 16)
            row.insert (row.end (),
                        { std::uint8_t (code), std::uint8_t (code >> 8) });
          else
            {
              put_float<std::uint32_t> (row, float (code),
                                        bits == 24 ? 16 : 23,
                                        bits == 24 ? 63 : 127);
              if (bits == 24)
                row.pop_back ();
            }
        }
      if (TIFFWriteScanline (t, row.data (), y) < 0)
        throw std::runtime_error ("cannot write linear DNG");
    }
}
}
