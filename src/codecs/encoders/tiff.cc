/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/output_tags.h"

#include <algorithm>
#include <exiv2/exiv2.hpp>
#include <glib/gi18n.h>
#include <system_error>
#include <tiffio.h>
#include <unistd.h>
#include <vector>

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
      || job.packets.xmp.size () > UINT32_MAX
      || job.packets.iptc.size () > UINT32_MAX || o.quality || o.discard_alpha
      || level < 0 || level > 9 || (o.tiff_predictor && !level)
      || (level && !TIFFIsCODECConfigured (COMPRESSION_ADOBE_DEFLATE)))
    throw std::invalid_argument ("unsupported TIFF output");
}

template <typename T>
static void
_page (TIFF *t, const sample_buffer<T> &pixels, precision depth,
       const pinned_asset *icc, const encoding_job &job, std::stop_token stop,
       std::span<const mask_layer> masks, std::size_t page)
{
  const auto &output = job.output;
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
  if (output.selected_metadata && output.selected_metadata->resolution)
    {
      const auto dpi = double (*output.selected_metadata->resolution);
      tag (TIFFTAG_XRESOLUTION, dpi);
      tag (TIFFTAG_YRESOLUTION, dpi);
      tag (TIFFTAG_RESOLUTIONUNIT, RESUNIT_INCH);
    }
  tag (TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize (t, 0));
  if (output.compression.value_or (0))
    {
      tag (TIFFTAG_COMPRESSION, COMPRESSION_ADOBE_DEFLATE);
      tag (TIFFTAG_ZIPQUALITY, *output.compression);
      if (output.tiff_predictor)
        tag (TIFFTAG_PREDICTOR, floating_point (depth)
                                    ? PREDICTOR_FLOATINGPOINT
                                    : PREDICTOR_HORIZONTAL);
    }
  if (!masks.empty ())
    {
      tag (TIFFTAG_SUBFILETYPE, FILETYPE_PAGE);
      tag (TIFFTAG_PAGENUMBER, int (page), int (masks.size () + 1));
      if (page || !output.mask_name)
        tag (TIFFTAG_PAGENAME,
             page ? masks[page - 1].name.c_str () : _ ("image"));
    }
  if (pixels.channels () == 1)
    tag (TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
  else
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
    }
  if (icc)
    {
      tag (TIFFTAG_ICCPROFILE, std::uint32_t (icc->bytes ().size ()),
           icc->bytes ().data ());
      tag (TIFFTAG_SOFTWARE, "darktable");
      const auto &packets = job.packets;
      if (output.selected_metadata && !packets.xmp.empty ())
        tag (TIFFTAG_XMLPACKET, std::uint32_t (packets.xmp.size ()),
             packets.xmp.data ());
      if (!packets.iptc.empty ())
        tag (TIFFTAG_RICHTIFFIPTC, std::uint32_t (packets.iptc.size ()),
             packets.iptc.data ());
      static const std::map<std::string, ttag_t> fields{
        { "artist", TIFFTAG_ARTIST },
        { "title", TIFFTAG_DOCUMENTNAME },
        { "description", TIFFTAG_IMAGEDESCRIPTION },
        { "copyright", TIFFTAG_COPYRIGHT }
      };
      for (const auto &[key, value] : output.metadata)
        tag (fields.at (key), value.c_str ());
    }
  // libtiff can difference scanlines in place
  std::vector<std::uint8_t> scratch;
  if (output.tiff_predictor)
    scratch.resize (TIFFScanlineSize (t));
  for (int y = 0; y < r.height; ++y)
    {
      check_canceled (stop);
      auto *row = pixels.raw ()->host
                  + std::size_t (y) * pixels.row_stride () * sizeof (T);
      if (output.tiff_predictor)
        {
          std::copy_n (row, scratch.size (), scratch.data ());
          row = scratch.data ();
        }
      if (TIFFWriteScanline (t, row, y) < 0)
        throw std::runtime_error ("cannot write TIFF row");
    }
  if (!TIFFWriteDirectory (t))
    throw std::runtime_error ("cannot write TIFF directory");
}

// EXIF shares the main image directory in TIFF. let Exiv2 relocate its
// subdirectories without ever giving it ownership of the destination path
static void
_merge (int fd, const encoding_job &job, std::stop_token stop)
{
  const auto &exif = job.packets.exif;
  Exiv2::ExifData fields;
  Exiv2::ExifParser::decode (fields, exif.data (), exif.size ());
  // Exiv2 can write to its input while merging TIFF directories
  g_autoptr (GMappedFile) file = g_mapped_file_new_from_fd (fd, true, nullptr);
  if (!file)
    throw std::runtime_error (_ ("cannot read TIFF for metadata"));
  const auto image
      = Exiv2::ImageFactory::open (reinterpret_cast<const Exiv2::byte *> (
                                       g_mapped_file_get_contents (file)),
                                   g_mapped_file_get_length (file));
  image->readMetadata ();
  image->writeXmpFromPacket (true);
  for (const auto &field : fields)
    {
      // uncompressed TIFF uses ImageWidth and ImageLength
      // (common/exif.cc:3502)
      if (!job.output.compression.value_or (0)
          && (field.key () == "Exif.Photo.PixelXDimension"
              || field.key () == "Exif.Photo.PixelYDimension"))
        continue;
      image->exifData ()[field.key ()] = field.value ();
    }
  image->writeMetadata ();
  auto &io = image->io ();
  if (lseek (fd, 0, SEEK_SET) < 0)
    throw std::system_error (errno, std::generic_category ());
  write_bytes (fd, { io.mmap (), io.size () }, stop);
  if (ftruncate (fd, io.size ()))
    throw std::system_error (errno, std::generic_category ());
}

static auto
_open (int fd, const char *mode)
{
  const int copy = dup (fd);
  if (copy < 0)
    throw std::system_error (errno, std::generic_category ());
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFFdOpen (copy, "output", mode), TIFFClose);
  if (!file)
    {
      close (copy);
      throw std::runtime_error ("cannot open TIFF");
    }
  return file;
}

static void
_write (int fd, const encoded_image &image, std::span<const mask_layer> masks,
        const encoding_job &job, std::stop_token stop)
{
  if (masks.size () >= UINT16_MAX)
    throw std::length_error (_ ("too many TIFF pages"));
  auto file = _open (fd, "w");
  const auto icc = embedded_icc (image);
  const auto page = [&] (const auto &pixels)
    { _page (file.get (), pixels, image.depth, &icc, job, stop, masks, 0); };
  if (image.depth == precision::f16)
    {
      const auto &pixels = std::get<image_buffer> (image.pixels);
      std::visit (page, pack_layer (pixels, image.depth, pixels.format ()));
    }
  else
    std::visit (page, image.pixels);

  const auto finish = [&]
    {
      if (!TIFFFlush (file.get ()))
        throw std::runtime_error ("cannot finish TIFF");
      file.reset ();
    };
  // append pages after Exiv2 rewrites the main directory (tiff.c:356)
  if (!job.packets.exif.empty ())
    {
      finish ();
      _merge (fd, job, stop);
      if (masks.empty ())
        return;
      if (lseek (fd, 0, SEEK_SET) < 0)
        throw std::system_error (errno, std::generic_category ());
      file = _open (fd, "a");
    }
  if (!masks.empty () && !job.output.mask_name && job.admit_layers)
    {
      const auto channels = job.delivery.model == color_model::cmyk ? 1 : 4;
      job.admit_layers (std::size_t (job.region.width) * job.region.height
                        * channels * (sample_bits (image.depth) / 8));
    }
  for (std::size_t i = 0; i < masks.size (); ++i)
    {
      check_canceled (stop);
      const auto &plane = masks[i].pixels;
      if (job.output.mask_name)
        _page (file.get (), plane, precision::f32, nullptr, job, stop, masks,
               i + 1);
      else
        {
          // match RGBA pages for GIMP without treating coverage as ink
          const auto format
              = job.delivery.model == color_model::cmyk
                    ? plane.format ()
                    : sample_format{ color_model::rgb, channel_role::alpha };
          std::visit (
              [&] (const auto &pixels)
                {
                  _page (file.get (), pixels, image.depth, nullptr, job, stop,
                         masks, i + 1);
                },
              pack_layer (plane, image.depth, format));
        }
    }
  finish ();
}

extern const encoder tiff_encoder{
  .validate = _validate,
  .encode = _write,
  .metadata = { .xmp = true, .exif = true, .iptc = true },
  .mask_name_limit = UINT32_MAX - 1
};
}
