/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/isobmff.h"

#include <avif/avif.h>
#include <cstring>

namespace dt
{
namespace
{
bool
_matches (encoded_bytes bytes)
{
  const avifROData data{ bytes.data (), bytes.size () };
  return avifPeekCompatibleFileType (&data);
}

void
_check (avifResult result)
{
  if (result != AVIF_RESULT_OK)
    throw std::invalid_argument (avifResultToString (result));
}

decoded_image
_read (const decode_context &ctx)
{
  const std::unique_ptr<avifDecoder, decltype (&avifDecoderDestroy)> reader (
      avifDecoderCreate (), avifDecoderDestroy);
  if (!reader)
    throw std::bad_alloc ();
  reader->ignoreXMP = true;
  _check (avifDecoderSetIOMemory (reader.get (), ctx.bytes ().data (),
                                  ctx.bytes ().size ()));
  _check (avifDecoderParse (reader.get ()));
  const auto &image = *reader->image;
  auto facts = ctx.facts (image_decoder::avif, image.width, image.height);
  ctx.admit_rgb (facts.full, std::size_t (image.width) * image.height * 8
                                 + image.icc.size);
  _check (avifDecoderNextImage (reader.get ()));
  if (int (image.width) != facts.full.width
      || int (image.height) != facts.full.height)
    throw std::invalid_argument ("inconsistent AVIF dimensions");
  if (image.exif.size)
    {
      std::size_t offset;
      _check (avifGetExifTiffHeaderOffset (image.exif.data, image.exif.size,
                                           &offset));
      read_exif (facts,
                 { image.exif.data + offset, image.exif.size - offset });
    }

  const auto transforms = image.transformFlags;
  facts.exif_orientation = item_orientation (
      transforms & AVIF_TRANSFORM_IROT ? image.irot.angle : 0,
      transforms & AVIF_TRANSFORM_IMIR ? image.imir.axis : -1);
  if (image.icc.size)
    facts.embedded_profile.emplace (
        encoded_bytes{ image.icc.data, image.icc.size });
  read_nclx (facts, image.colorPrimaries, image.transferCharacteristics);
  const auto profile = facts.cicp.value_or (DT_COLORSPACE_SRGB);

  // unpack to 16-bit straight RGBA directly, including 10- and 12-bit sources
  avifRGBImage rgb;
  avifRGBImageSetDefaults (&rgb, &image);
  rgb.format = AVIF_RGB_FORMAT_RGBA;
  rgb.depth = 16;
  rgb.alphaPremultiplied = false;
  std::vector<std::uint16_t> samples (std::size_t (image.width) * image.height
                                      * 4);
  rgb.pixels = reinterpret_cast<uint8_t *> (samples.data ());
  rgb.rowBytes = image.width * 8;
  _check (avifImageYUVToRGB (&image, &rgb));
  if (transforms & AVIF_TRANSFORM_CLAP)
    {
      // crop RGB, since odd chroma offsets may require the complete YUV grid
      avifCropRect r;
      if (!avifCropRectFromCleanApertureBox (&r, &image.clap, image.width,
                                             image.height, &reader->diag))
        throw std::invalid_argument ("invalid AVIF clean aperture");
      for (std::size_t y = 0; y < r.height; ++y)
        std::memmove (samples.data () + y * r.width * 4,
                      samples.data () + ((y + r.y) * image.width + r.x) * 4,
                      r.width * 8);
      samples.resize (std::size_t (r.width) * r.height * 4);
      facts.full = facts.active = { 0, 0, int (r.width), int (r.height) };
    }
  auto pixels
      = unpack_samples<std::uint16_t> (facts.full, samples, 4, 1.f / 65535);
  return ctx.finish_rgb (std::move (facts), std::move (pixels), profile);
}
}
extern const decoder avif_decoder{ _matches, _read };
}
