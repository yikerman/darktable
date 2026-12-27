/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/dng.h"
#include "core/work_queue.h"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <tiffio.h>
#include <unistd.h>

namespace dt
{
void
write_dng (int fd, const input_facts &f,
           const decltype (decoded_image::pixels) &mosaic,
           std::stop_token stop, const metadata_fields &metadata, bool mark)
{
  const bool integer
      = std::holds_alternative<sample_buffer<std::uint16_t>> (mosaic);
  const auto frame = integer ? f.full : f.active;
  std::visit (
      [&] (const auto &pixels)
        {
          if (pixels.format ()
                  != sample_format{ color_model::none, channel_role::sensor }
              || pixels.bounds () != frame || !f.traits ().color_sensor ())
            throw std::invalid_argument ("expected a camera mosaic");
        },
      mosaic);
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
  tag (TIFFTAG_IMAGEWIDTH, frame.width);
  tag (TIFFTAG_IMAGELENGTH, frame.height);
  tag (TIFFTAG_SAMPLESPERPIXEL, 1);
  tag (TIFFTAG_BITSPERSAMPLE, integer ? 16 : 32);
  tag (TIFFTAG_SAMPLEFORMAT,
       integer ? SAMPLEFORMAT_UINT : SAMPLEFORMAT_IEEEFP);
  tag (TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  tag (TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize (file.get (), 0));
  tag (TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_CFA);
  const std::uint32_t white
      = integer ? std::uint32_t (std::lround (f.white)) : 1;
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
  if (integer)
    {
      std::array<float, 4> black;
      const int phase = (b.x & 1) + 2 * (b.y & 1);
      for (int i = 0; i < 4; ++i)
        black[i] = f.black[i ^ phase];
      tag (TIFFTAG_BLACKLEVELREPEATDIM, repeat.data ());
      tag (TIFFTAG_BLACKLEVEL, 4, black.data ());
      const std::array<std::uint32_t, 4> edges{
        std::uint32_t (b.y), std::uint32_t (b.x),
        std::uint32_t (b.y + b.height), std::uint32_t (b.x + b.width)
      };
      tag (TIFFTAG_ACTIVEAREA, edges.data ());
      if (mark)
        {
          constexpr std::string_view marker
              = R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="" xmlns:darktable="http://darktable.sf.net/" darktable:neural_restore="raw-denoise"/></rdf:RDF></x:xmpmeta>)";
          tag (TIFFTAG_XMLPACKET, std::uint32_t (marker.size ()),
               marker.data ());
        }
    }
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
  std::visit (
      [&] (const auto &pixels)
        {
          for (int y = 0; y < frame.height; ++y)
            {
              check_canceled (stop);
              auto *p = pixels.raw ()->host
                        + std::size_t (y) * pixels.row_stride ()
                              * (integer ? sizeof (std::uint16_t)
                                         : sizeof (float));
              if (TIFFWriteScanline (file.get (), p, y) < 0)
                throw std::runtime_error ("cannot write DNG samples");
            }
        },
      mosaic);
  if (!TIFFWriteDirectory (file.get ()))
    throw std::runtime_error ("cannot write DNG directory");
  auto value = [&] (const char *key)
    {
      auto it = metadata.find (key);
      return it == metadata.end () ? 0.
                                   : fact_number (it->second).value_or (0.);
    };
  const auto exposure = value ("exposure"), lens = value ("focal_length"),
             aperture = value ("aperture"),
             iso = std::max (double (f.iso), value ("iso"));
  if (exposure > 0 || lens > 0 || aperture > 0 || iso > 0
      || f.camera_bias != 0)
    {
      TIFFCreateEXIFDirectory (file.get ());
      if (exposure > 0)
        tag (EXIFTAG_EXPOSURETIME, exposure);
      if (aperture > 0)
        tag (EXIFTAG_FNUMBER, aperture);
      if (lens > 0)
        tag (EXIFTAG_FOCALLENGTH, lens);
      if (f.camera_bias != 0)
        tag (EXIFTAG_EXPOSUREBIASVALUE, double (f.camera_bias));
      if (iso > 0)
        {
          const auto code
              = std::uint16_t (std::lround (std::min (65535., iso)));
          tag (EXIFTAG_ISOSPEEDRATINGS, 1, &code);
        }
      toff_t offset;
      if (!TIFFWriteCustomDirectory (file.get (), &offset)
          || !TIFFSetDirectory (file.get (), 0))
        throw std::runtime_error ("cannot write DNG EXIF directory");
      tag (TIFFTAG_EXIFIFD, offset);
      if (!TIFFRewriteDirectory (file.get ()))
        throw std::runtime_error ("cannot attach DNG EXIF directory");
    }
  if (!TIFFFlush (file.get ()))
    throw std::runtime_error ("cannot finish DNG");
}
}
