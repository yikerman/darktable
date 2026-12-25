/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"

#include <climits>
#include <cstring>
#include <magick/api.h>
#include <stdexcept>

namespace dt
{
namespace
{
// only these raster formats belong to GraphicsMagick. never delegate RAWs
// or retry a source whose dedicated codec is unavailable.
const char *
_format (encoded_bytes bytes)
{
  const std::string_view b (reinterpret_cast<const char *> (bytes.data ()),
                            bytes.size ());
  if (b.starts_with ("BM"))
    return "BMP";
  if (b.starts_with ("GIF87a") || b.starts_with ("GIF89a"))
    return "GIF";
  if (b.starts_with ("id=ImageMagick"))
    return "MIFF";
  if (b.starts_with ("SIMPLE  ="))
    return "FITS";
  if (b.starts_with ("\x8a"
                     "MNG\r\n\x1a\n"))
    return "MNG";
  if (b.starts_with ("\x8b"
                     "JNG\r\n\x1a\n"))
    return "JNG";
  if (b.starts_with ("SDPX") || b.starts_with ("XPDS"))
    return "DPX";
  if (b.starts_with ("\x80\x2a\x5f\xd7") || b.starts_with ("\xd7\x5f\x2a\x80"))
    return "CIN";
  if (b.size () >= 132 && b.substr (128, 4) == "DICM")
    return "DCM";
  return nullptr;
}

bool
_matches (encoded_bytes b)
{
  return _format (b) != nullptr;
}

struct magick_exception : ExceptionInfo
{
  magick_exception () { GetExceptionInfo (this); }
  ~magick_exception () { DestroyExceptionInfo (this); }
};

struct magick_runtime
{
  magick_runtime ()
  {
    magick_exception error;
    if (!InitializeMagickEx (nullptr, MAGICK_OPT_NO_SIGNAL_HANDER, &error))
      throw std::runtime_error ("cannot initialize GraphicsMagick");
  }
  ~magick_runtime () { DestroyMagick (); }
};

encoded_bytes
_profile (const Image *image, const char *name)
{
  std::size_t size;
  const auto *data = GetImageProfile (image, name, &size);
  return data ? encoded_bytes{ data, size } : encoded_bytes{};
}

decoded_image
_read (const decode_context &ctx)
{
  static const magick_runtime runtime;
  magick_exception error;
  const std::unique_ptr<ImageInfo, decltype (&DestroyImageInfo)> info (
      CloneImageInfo (nullptr), DestroyImageInfo);
  if (!info)
    throw std::bad_alloc ();
  const auto bytes = ctx.bytes ();
  const auto format = _format (bytes);
  std::strcpy (info->magick, format);
  info->affirm = MagickTrue;
  const auto read = [&] (auto decode)
    {
      std::unique_ptr<Image, decltype (&DestroyImageList)> image (
          decode (info.get (), bytes.data (), bytes.size (), &error),
          DestroyImageList);
      if (!image || error.severity >= ErrorException
          || std::strcmp (image->magick, format))
        throw std::invalid_argument ("invalid GraphicsMagick input");
      return image;
    };
  auto header = read (PingBlob);
  if (header->columns > INT_MAX || header->rows > INT_MAX)
    throw std::length_error ("GraphicsMagick image too large");
  auto facts
      = ctx.facts (image_decoder::magick, header->columns, header->rows);
  const auto count = std::size_t (header->columns) * header->rows;
  ctx.admit_rgb (facts.full, count
                                 * (sizeof (PixelPacket) + sizeof (IndexPacket)
                                    + 4 * sizeof (std::uint16_t)));
  header.reset ();

  // requesting a scene range during a FITS header probe fails in
  // GraphicsMagick 1.3.45
  info->subrange = 1;
  auto image = read (BlobToImage);
  if (image->columns != unsigned (facts.full.width)
      || image->rows != unsigned (facts.full.height) || image->next)
    throw std::invalid_argument ("inconsistent GraphicsMagick frame");
  if (image->orientation != UndefinedOrientation)
    facts.exif_orientation = image->orientation;
  if (const auto exif = _profile (image.get (), "EXIF"); !exif.empty ())
    read_exif (facts, exif);
  auto icc = _profile (image.get (), "ICM");
  if (icc.empty ())
    icc = _profile (image.get (), "ICC");
  if (!icc.empty ())
    {
      if (ctx.admit)
        ctx.admit (2 * icc.size ());
      facts.embedded_profile.emplace (icc);
    }

  const auto dispatch = [&] (const char *map, StorageType type, void *pixels)
    {
      if (!DispatchImage (image.get (), 0, 0, image->columns, image->rows, map,
                          type, pixels, &error)
          || error.severity >= ErrorException)
        throw std::invalid_argument ("invalid GraphicsMagick pixels");
    };
  if (IsCMYKColorspace (image->colorspace))
    {
      if (image->matte)
        throw std::invalid_argument ("unsupported CMYK alpha");
      std::vector<std::uint16_t> cmyk (count * 4);
      dispatch ("CMYK", ShortPixel, cmyk.data ());
      return ctx.finish_cmyk (std::move (facts), cmyk.data (), 16, false);
    }
  if (!IsRGBColorspace (image->colorspace)
      && image->colorspace != sRGBColorspace)
    {
      if (!icc.empty ()
          || (!IsYCbCrColorspace (image->colorspace)
              && image->colorspace != CineonLogRGBColorspace)
          || !TransformColorspace (image.get (), RGBColorspace))
        throw std::invalid_argument ("unsupported GraphicsMagick colorspace");
    }
  auto rgba = image_buffer::allocate (
      facts.full, { color_model::rgb, channel_role::alpha });
  dispatch ("RGBA", FloatPixel, rgba.raw ()->host);
  rgba.raw ()->set_host_dirty ();
  return ctx.finish_rgb (std::move (facts), std::move (rgba),
                         DT_COLORSPACE_SRGB);
}
}

extern const decoder magick_decoder{ _matches, _read };
}
