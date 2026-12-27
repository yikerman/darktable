/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/dng.h"
#include "core/work_queue.h"

#include <algorithm>
#include <system_error>
#include <tiffio.h>
#include <unistd.h>

namespace dt
{
void
write_dng (int fd, const input_facts &f, const image_buffer &mosaic,
           std::stop_token stop)
{
  if (mosaic.format ()
          != sample_format{ color_model::none, channel_role::sensor }
      || mosaic.bounds () != f.active || !f.traits ().color_sensor ())
    throw std::invalid_argument ("expected a normalized camera mosaic");
  check_canceled (stop);
  const int copy = dup (fd);
  if (copy < 0)
    throw std::system_error (errno, std::generic_category ());
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFFdOpen (copy, "derived original", "w"), TIFFClose);
  if (!file)
    {
      close (copy);
      throw std::runtime_error ("cannot create DNG");
    }
  auto tag = [&] (ttag_t key, auto... values)
    {
      if (!TIFFSetField (file.get (), key, values...))
        throw std::runtime_error ("cannot set DNG field");
    };
  const auto b = f.active;
  const std::array<std::uint8_t, 4> version{ 1, 4, 0, 0 };
  tag (TIFFTAG_DNGVERSION, version.data ());
  tag (TIFFTAG_DNGBACKWARDVERSION, version.data ());
  tag (TIFFTAG_MAKE, f.make.c_str ());
  tag (TIFFTAG_MODEL, f.model.c_str ());
  const std::string model = f.make.empty () && f.model.empty ()
                                ? "darktable"
                                : f.make + " " + f.model;
  tag (TIFFTAG_UNIQUECAMERAMODEL, model.c_str ());
  tag (TIFFTAG_SOFTWARE, "darktable");
  tag (TIFFTAG_ORIENTATION, f.exif_orientation);
  tag (TIFFTAG_IMAGEWIDTH, b.width);
  tag (TIFFTAG_IMAGELENGTH, b.height);
  tag (TIFFTAG_SAMPLESPERPIXEL, 1);
  tag (TIFFTAG_BITSPERSAMPLE, 32);
  tag (TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  tag (TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  tag (TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize (file.get (), 0));
  tag (TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_CFA);
  const std::uint32_t white = 1;
  tag (TIFFTAG_WHITELEVEL, 1, &white);
  const std::uint16_t n = f.xtrans ? 6 : 2;
  const std::array<std::uint16_t, 2> repeat{ n, n };
  tag (TIFFTAG_CFAREPEATPATTERNDIM, repeat.data ());
  // DNG names the CFA relative to the cropped origin (DNG 1.7.1, ActiveArea)
  std::array<std::uint8_t, 36> pattern{};
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x)
      pattern[y * n + x] = f.xtrans
                               ? (*f.xtrans)[(b.y + y) % 6 * 6 + (b.x + x) % 6]
                               : f.cfa.at (b.x + x, b.y + y);
  tag (TIFFTAG_CFAPATTERN, n * n, pattern.data ());
  if (f.fourth)
    {
      const std::array<std::uint8_t, 4> planes{ 0, 1, 2, 3 };
      tag (TIFFTAG_CFAPLANECOLOR, 4, planes.data ());
    }
  if (f.xyz_to_camera)
    {
      std::array<float, 12> matrix{};
      std::ranges::copy (*f.xyz_to_camera, matrix.begin ());
      if (f.fourth)
        std::ranges::copy (f.fourth->xyz, matrix.begin () + 9);
      tag (TIFFTAG_COLORMATRIX1, f.fourth ? 12 : 9, matrix.data ());
      tag (TIFFTAG_CALIBRATIONILLUMINANT1, 21);
    }
  if (f.as_shot_neutral)
    {
      std::array<float, 4> neutral{};
      std::ranges::copy (*f.as_shot_neutral, neutral.begin ());
      if (f.fourth)
        neutral.back () = f.fourth->neutral;
      tag (TIFFTAG_ASSHOTNEUTRAL, f.fourth ? 4 : 3, neutral.data ());
    }
  if (f.baseline_exposure)
    tag (TIFFTAG_BASELINEEXPOSURE, double (f.baseline_exposure));
  for (int y = 0; y < b.height; ++y)
    {
      check_canceled (stop);
      auto *p = mosaic.raw ()->host
                + std::size_t (y) * mosaic.row_stride () * sizeof (float);
      if (TIFFWriteScanline (file.get (), p, y) < 0)
        throw std::runtime_error ("cannot write DNG samples");
    }
  if (!TIFFWriteDirectory (file.get ()) || !TIFFFlush (file.get ()))
    throw std::runtime_error ("cannot finish DNG");
}
}
