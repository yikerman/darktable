/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// a picture has only finite samples, whatever its file holds

#include "codecs/input.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (!value)
    {
      std::fprintf (stderr, "failed line %u\n", at.line ());
      std::abort ();
    }
}

constexpr float none = NAN, inf = INFINITY;
constexpr std::array<std::array<float, 3>, 4> colors{
  { { none, .5f, -2 }, { inf, 1, 2 }, { .25f, -inf, 4 }, { 1, 2, 3 } }
};

template <typename T>
static pinned_source
_tiff (const std::filesystem::path &path, bool alpha)
{
  {
    const auto file = cases::create_tiff (path);
    auto *t = file.get ();
    TIFFSetField (t, TIFFTAG_IMAGEWIDTH, int (colors.size ()));
    TIFFSetField (t, TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
    TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 8 * int (sizeof (T)));
    TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, alpha ? 4 : 3);
    const std::uint16_t extra = EXTRASAMPLE_UNASSALPHA;
    if (alpha)
      TIFFSetField (t, TIFFTAG_EXTRASAMPLES, 1, &extra);
    std::vector<std::uint8_t> row;
    for (const auto &color : colors)
      {
        for (const float v : color)
          cases::put_float<T> (row, v, sizeof (T) == 4 ? 23 : 10,
                               sizeof (T) == 4 ? 127 : 15);
        if (alpha)
          cases::put_float<std::uint32_t> (row, .5f, 23, 127);
      }
    _check (TIFFWriteScanline (t, row.data (), 0) == 1);
  }
  return pinned_source::read (path).value ();
}

static void
_expect (const image_buffer &image, float largest)
{
  const auto wanted = [&] (float v)
    { return std::isnan (v) ? 0 : std::clamp (v, -largest, largest); };
  for (int x = 0; x < int (colors.size ()); ++x)
    for (int c = 0; c < 3; ++c)
      _check (image (x, 0, c) == wanted (colors[x][c]));
}

static bool
_bounded (const decoded_image &image)
{
  const auto &samples = std::get<image_buffer> (image.pixels);
  const auto r = samples.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < samples.channels (); ++c)
        if (!(std::abs (samples (x, y, c)) <= 1e9f))
          return false;
  return true;
}

int
main ()
{
  const cases::profile paths;
  const auto path = paths.output / "samples";

  const auto read = [] (const pinned_source &source)
    {
      return decode_source (source, decode_quality::full,
                            DT_COLORSPACE_LIN_REC709);
    };
  // a half float ends at 65504
  _expect (read (_tiff<std::uint16_t> (path, false)).rgb (), 65504);
  for (const bool alpha : { false, true })
    {
      const auto source = _tiff<std::uint32_t> (path, alpha);
      _expect (read (source).rgb (), 1e9f);
      // a matrix mixes the channels, and a curve makes bright light brighter
      for (const auto profile :
           { DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_ADOBERGB,
             DT_COLORSPACE_SRGB, DT_COLORSPACE_PQ_REC2020,
             DT_COLORSPACE_HLG_REC2020 })
        _check (_bounded (
            decode_source (source, decode_quality::full,
                           { DT_COLORSPACE_LIN_REC709, { profile } })));
    }

  for (const int bits : { 16, 32 })
    {
      cases::write_sensor (
          path, { .kind = input_kind::bayer, .bits = bits, .floating = true },
          [] (int x, int y)
            {
              return x == 5 && y == 7 ? none : x == 6 && y == 7 ? inf : .5f;
            });
      const auto original
          = decode_source (pinned_source::read (path).value ());
      const auto &sensor = std::get<image_buffer> (original.pixels);
      _check (_bounded (original) && sensor (5, 7) == 0
              && sensor (6, 7) == (bits == 16 ? 65504 : 1e9f));
    }
}
