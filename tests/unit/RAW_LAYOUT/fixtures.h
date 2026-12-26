/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/input_kind.h"
#include "tests/unit/INPUT/fixtures.h"

#include <bit>
#include <functional>
#include <vector>

namespace dt::cases
{
struct sensor_layout
{
  input_kind kind;
  int bits = 16;
  bool floating = false;
  int orientation = 1;
  bool neutral = true, matrix = true;
};

// relative to the active origin
constexpr int sensor_width = 91, sensor_height = 83, sensor_left = 3,
              sensor_top = 1;
constexpr std::uint32_t sensor_active[]{ sensor_top, sensor_left,
                                         sensor_height - 1, sensor_width - 1 };
constexpr std::array<float, 4> integer_black{ 64, 128, 192, 256 },
    float_black{ .03125f, .0625f, .09375f, .125f };
constexpr std::uint32_t integer_white = 4160;

// Canon PowerShot G1, planes in dcraw's order green, magenta, cyan and yellow
constexpr std::array<float, 12> four_matrix{
  -.4778f, .9467f, .2172f, .4743f,  -.1141f, .4344f,
  -.5146f, .9908f, .6077f, -.1566f, 1.1051f, .0557f
};
constexpr std::array<float, 4> four_neutral{ .5f, 1, .75f, .625f };

// exact in every sample type, and distinct at the mirrored sites
inline float
sensor_signal (int x, int y)
{
  return (1 + (37 * x + 41 * y) % 61) / 64.f;
}

template <typename T>
void
put_float (std::vector<std::uint8_t> &row, float value, int mantissa, int bias)
{
  const auto bits = std::bit_cast<std::uint32_t> (value);
  const int exponent = bits >> 23 & 255, last = 2 * bias + 1;
  T code = 0;
  if (exponent)
    code = T (((exponent == 255 ? last : exponent - 127 + bias) << mantissa)
              | ((bits & 0x7fffff) >> (23 - mantissa)));
  if (bits >> 31)
    code |= T ((last + 1) << mantissa);
  for (std::size_t i = 0; i < sizeof (T); ++i)
    row.push_back (std::uint8_t (code >> 8 * i));
}

inline void
write_sensor (const std::filesystem::path &path, const sensor_layout &layout,
              const std::function<float (int, int)> &signal = sensor_signal,
              const std::function<void (TIFF *)> &more_tags = {})
{
  const auto file = create_tiff (path);
  auto *t = file.get ();
  const bool mono = layout.kind == input_kind::monochrome,
             four = layout.kind == input_kind::four_color;
  const std::uint8_t version[]{ 1, 4, 0, 0 };
  TIFFSetField (t, TIFFTAG_DNGVERSION, version);
  TIFFSetField (t, TIFFTAG_MAKE, "test");
  TIFFSetField (t, TIFFTAG_MODEL, "camera");
  TIFFSetField (t, TIFFTAG_UNIQUECAMERAMODEL, "test camera");
  if (four)
    {
      if (layout.neutral)
        TIFFSetField (t, TIFFTAG_ASSHOTNEUTRAL, 4, four_neutral.data ());
      if (layout.matrix)
        TIFFSetField (t, TIFFTAG_COLORMATRIX1, 12, four_matrix.data ());
    }
  else if (!mono)
    {
      const float neutral[]{ 1, 1, 1 }, matrix[]{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
      TIFFSetField (t, TIFFTAG_ASSHOTNEUTRAL, 3, neutral);
      TIFFSetField (t, TIFFTAG_COLORMATRIX1, 9, matrix);
    }
  TIFFSetField (t, TIFFTAG_CALIBRATIONILLUMINANT1, 21);
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, sensor_width);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, sensor_height);
  TIFFSetField (t, TIFFTAG_ORIENTATION, layout.orientation);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 1);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, layout.bits);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT,
                layout.floating ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  TIFFSetField (t, TIFFTAG_ROWSPERSTRIP, sensor_height);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, mono ? 34892 : PHOTOMETRIC_CFA);
  const std::uint16_t repeat[]{ 2, 2 };
  if (!mono)
    {
      const std::uint8_t cygm[]{ 1, 4, 5, 3 }, bayer[]{ 0, 1, 1, 2 },
          planes[]{ 1, 4, 3, 5 };
      TIFFSetField (t, TIFFTAG_CFAREPEATPATTERNDIM, repeat);
      TIFFSetField (t, TIFFTAG_CFAPATTERN, 4, four ? cygm : bayer);
      if (four)
        TIFFSetField (t, TIFFTAG_CFAPLANECOLOR, 4, planes);
    }
  const auto &black = layout.floating ? float_black : integer_black;
  TIFFSetField (t, TIFFTAG_BLACKLEVELREPEATDIM, repeat);
  TIFFSetField (t, TIFFTAG_BLACKLEVEL, 4, black.data ());
  if (!layout.floating)
    TIFFSetField (t, TIFFTAG_WHITELEVEL, 1, &integer_white);
  TIFFSetField (t, TIFFTAG_ACTIVEAREA, sensor_active);
  if (more_tags)
    more_tags (t);

  const float white = layout.floating ? 1 : integer_white;
  for (int y = 0; y < sensor_height; ++y)
    {
      std::vector<std::uint8_t> row;
      for (int x = 0; x < sensor_width; ++x)
        {
          const float base
              = black[2 * ((y + sensor_top) & 1) + ((x + sensor_left) & 1)];
          const float value = base + signal (x, y) * (white - base);
          if (!layout.floating)
            {
              const auto code = std::uint16_t (value);
              row.insert (row.end (),
                          { std::uint8_t (code), std::uint8_t (code >> 8) });
            }
          else if (layout.bits == 16)
            put_float<std::uint16_t> (row, value, 10, 15);
          else
            put_float<std::uint32_t> (row, value, layout.bits == 24 ? 16 : 23,
                                      layout.bits == 24 ? 63 : 127);
          if (layout.bits == 24)
            row.pop_back ();
        }
      if (TIFFWriteScanline (t, row.data (), y) < 0)
        throw std::runtime_error ("cannot write sensor fixture");
    }
}
}
