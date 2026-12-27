/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/output_tags.h"
#include "dt_hl_layer_f16_cpu.h"

#include <system_error>
#include <tiffio.h>
#include <unistd.h>

namespace dt
{
static void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const int level = o.compression.value_or (0);
  const auto depth = job.depth;
  if ((depth != precision::u8 && depth != precision::u16
       && !floating_point (depth))
      || o.quality || o.discard_alpha || level < 0 || level > 9
      || (level && !TIFFIsCODECConfigured (COMPRESSION_ADOBE_DEFLATE)))
    throw std::invalid_argument ("unsupported TIFF output");
}

template <typename T>
static void
_page (TIFF *t, const sample_buffer<T> &pixels, precision depth,
       const pinned_asset *icc, const export_output &output,
       std::stop_token stop)
{
  const auto tag = [&] (ttag_t id, auto... args)
    {
      if (!TIFFSetField (t, id, args...))
        throw std::runtime_error ("cannot set TIFF field");
    };
  const auto r = pixels.bounds ();
  tag (TIFFTAG_IMAGEWIDTH, r.width);
  tag (TIFFTAG_IMAGELENGTH, r.height);
  tag (TIFFTAG_BITSPERSAMPLE, sample_bits (depth));
  tag (TIFFTAG_SAMPLEFORMAT,
       floating_point (depth) ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT);
  tag (TIFFTAG_SAMPLESPERPIXEL, pixels.channels ());
  tag (TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  tag (TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
  tag (TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize (t, 0));
  if (output.compression.value_or (0))
    {
      tag (TIFFTAG_COMPRESSION, COMPRESSION_ADOBE_DEFLATE);
      tag (TIFFTAG_ZIPQUALITY, *output.compression);
    }
  if (output.mask_name)
    {
      tag (TIFFTAG_SUBFILETYPE, FILETYPE_PAGE);
      tag (TIFFTAG_PAGENUMBER, icc ? 0 : 1, 2);
    }
  if (icc)
    {
      const bool inks = pixels.format ().role == channel_role::ink;
      tag (TIFFTAG_PHOTOMETRIC,
           inks ? PHOTOMETRIC_SEPARATED : PHOTOMETRIC_RGB);
      if (inks)
        tag (TIFFTAG_INKSET, INKSET_CMYK);
      else
        {
          std::uint16_t alpha = EXTRASAMPLE_UNASSALPHA;
          tag (TIFFTAG_EXTRASAMPLES, 1, &alpha);
        }
      tag (TIFFTAG_ICCPROFILE, std::uint32_t (icc->bytes ().size ()),
           icc->bytes ().data ());
      tag (TIFFTAG_SOFTWARE, "darktable");
      static const std::map<std::string, ttag_t> fields{
        { "artist", TIFFTAG_ARTIST },
        { "title", TIFFTAG_DOCUMENTNAME },
        { "description", TIFFTAG_IMAGEDESCRIPTION },
        { "copyright", TIFFTAG_COPYRIGHT }
      };
      for (const auto &[key, value] : output.metadata)
        tag (fields.at (key), value.c_str ());
    }
  else
    {
      // coverage is a scalar, independent of color transforms and image
      // quantization
      tag (TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
      tag (TIFFTAG_PAGENAME, output.mask_name->c_str ());
    }
  for (int y = 0; y < r.height; ++y)
    {
      check_canceled (stop);
      auto *row = pixels.raw ()->host
                  + std::size_t (y) * pixels.row_stride () * sizeof (T);
      if (TIFFWriteScanline (t, row, y) < 0)
        throw std::runtime_error ("cannot write TIFF row");
    }
  if (!TIFFWriteDirectory (t))
    throw std::runtime_error ("cannot write TIFF directory");
}

static void
_write (int fd, const encoded_image &image, const image_buffer *mask,
        const export_output &output, std::stop_token stop)
{
  const int copy = dup (fd);
  if (copy < 0)
    throw std::system_error (errno, std::generic_category ());
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFFdOpen (copy, "output", "w"), TIFFClose);
  if (!file)
    {
      close (copy);
      throw std::runtime_error ("cannot open TIFF");
    }
  const auto icc = embedded_icc (image);
  const auto page = [&] (const auto &pixels)
    { _page (file.get (), pixels, image.depth, &icc, output, stop); };
  if (image.depth == precision::f16)
    {
      const auto &pixels = std::get<image_buffer> (image.pixels);
      auto half = sample_buffer<std::uint16_t>::allocate (
          pixels.bounds (), pixels.format (), pixels.grid ());
      if (dt_hl_layer_f16_cpu (pixels.raw (), 0, half.raw ()))
        throw std::runtime_error ("TIFF sample packing failed");
      page (half);
    }
  else
    std::visit (page, image.pixels);
  if (mask)
    _page (file.get (), *mask, precision::f32, nullptr, output, stop);
  if (!TIFFFlush (file.get ()))
    throw std::runtime_error ("cannot finish TIFF");
}

extern const encoder tiff_encoder{ _validate, _write };
}
