/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"

#include <webp/encode.h>
#include <webp/mux.h>

namespace dt
{
static void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const int quality = o.quality.value_or (95);
  const int lossless = o.compression.value_or (0);
  const auto &r = job.region;
  if (job.delivery.model != color_model::rgb || job.depth != precision::u8
      || dt_colorspaces_hdr_transfer (job.delivery.settings.type)
      || o.mask_name || o.webp < webp_hint::automatic
      || o.webp > webp_hint::graphic || quality < 0 || quality > 100
      || (lossless != 0 && lossless != 1) || r.width > WEBP_MAX_DIMENSION
      || r.height > WEBP_MAX_DIMENSION)
    throw std::invalid_argument ("unsupported WebP output");
}

static void
_write (int fd, const encoded_image &image, const image_buffer *,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  const auto &pixels = std::get<sample_buffer<std::uint8_t>> (image.pixels);
  const auto r = pixels.bounds ();
  WebPConfig config;
  const auto preset = output.webp == webp_hint::graphic ? WEBP_PRESET_DRAWING
                      : output.webp == webp_hint::photo ? WEBP_PRESET_PHOTO
                      : output.webp == webp_hint::picture
                          ? WEBP_PRESET_PICTURE
                          : WEBP_PRESET_DEFAULT;
  if (!WebPConfigPreset (&config, preset, output.quality.value_or (95)))
    throw std::runtime_error ("cannot configure WebP encoder");
  config.lossless = output.compression.value_or (0);
  config.image_hint = static_cast<WebPImageHint> (output.webp);
  config.method = 6;
  config.exact = 1;
  config.use_sharp_yuv = 1;
  if (!WebPValidateConfig (&config))
    throw std::invalid_argument ("invalid WebP configuration");

  WebPMemoryWriter writer;
  WebPMemoryWriterInit (&writer);
  const std::unique_ptr<WebPMemoryWriter, decltype (&WebPMemoryWriterClear)>
      data (&writer, WebPMemoryWriterClear);
  WebPPicture picture;
  if (!WebPPictureInit (&picture))
    throw std::runtime_error ("cannot initialize WebP picture");
  const std::unique_ptr<WebPPicture, decltype (&WebPPictureFree)> release (
      &picture, WebPPictureFree);
  picture.width = r.width;
  picture.height = r.height;
  picture.use_argb = 1;
  picture.writer = WebPMemoryWrite;
  picture.custom_ptr = &writer;
  picture.user_data = &stop;
  picture.progress_hook = [] (int, const WebPPicture *p) -> int
    {
      return !static_cast<std::stop_token *> (p->user_data)->stop_requested ();
    };
  const auto import
      = output.discard_alpha ? WebPPictureImportRGBX : WebPPictureImportRGBA;
  if (!import (&picture, pixels.raw ()->host, pixels.row_stride ())
      || !WebPEncode (&config, &picture))
    {
      check_canceled (stop);
      throw std::runtime_error ("WebP encoding failed");
    }

  const std::unique_ptr<WebPMux, decltype (&WebPMuxDelete)> mux (
      WebPMuxNew (), WebPMuxDelete);
  if (!mux)
    throw std::bad_alloc ();
  const WebPData encoded{ writer.mem, writer.size };
  if (WebPMuxSetImage (mux.get (), &encoded, 0) != WEBP_MUX_OK)
    throw std::runtime_error ("cannot attach WebP image");
  const auto profile = image.icc->bytes ();
  const auto chunk
      = [&] (const char *name, std::span<const std::uint8_t> bytes)
    {
      const WebPData data{ bytes.data (), bytes.size () };
      if (!bytes.empty ()
          && WebPMuxSetChunk (mux.get (), name, &data, 0) != WEBP_MUX_OK)
        throw std::runtime_error ("cannot attach WebP metadata");
    };
  chunk ("ICCP", profile);
  chunk ("EXIF", job.packets.exif);
  chunk ("XMP ", job.packets.xmp_bytes ());

  WebPData file{};
  const std::unique_ptr<WebPData, decltype (&WebPDataClear)> clear (
      &file, WebPDataClear);
  if (WebPMuxAssemble (mux.get (), &file) != WEBP_MUX_OK)
    throw std::runtime_error ("WebP mux failed");
  write_bytes (fd, { file.bytes, file.size }, stop);
}

extern const encoder webp_encoder{ _validate,
                                   _write,
                                   { .xmp = true, .exif = true } };
}
