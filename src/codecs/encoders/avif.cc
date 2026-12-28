/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/output_tags.h"

#include <avif/avif.h>
#include <cmath>

namespace dt
{
static bool
_available ()
{
  return avifCodecName (AVIF_CODEC_CHOICE_AUTO, AVIF_CODEC_FLAG_CAN_ENCODE)
         != nullptr;
}

static void
_validate (const encoding_job &job)
{
  validate_yuv (job);
  const int speed = job.output.compression.value_or (8);
  const auto &region = job.region;
  if (job.output.monochrome
      && (job.output.sampling != jpeg_sampling::automatic
          || !output_cicp (job.delivery)))
    throw std::invalid_argument (
        "monochrome AVIF requires a native color encoding and no subsampling");
  if (speed < AVIF_SPEED_SLOWEST || speed > AVIF_SPEED_FASTEST
      || region.width > 65536 || region.height > 65536)
    throw std::invalid_argument (
        "unsupported AVIF encoder speed or dimensions");
}

static void
_check (avifResult result)
{
  if (result != AVIF_RESULT_OK)
    throw std::runtime_error (avifResultToString (result));
}

static void
_write (int fd, const encoded_image &image, std::span<const mask_layer>,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  const auto quality = output.quality.value_or (95);
  const auto sampling = yuv_sampling (output);
  const auto format
      = output.monochrome                   ? AVIF_PIXEL_FORMAT_YUV400
        : sampling == jpeg_sampling::yuv444 ? AVIF_PIXEL_FORMAT_YUV444
        : sampling == jpeg_sampling::yuv422 ? AVIF_PIXEL_FORMAT_YUV422
                                            : AVIF_PIXEL_FORMAT_YUV420;
  const auto *pixels
      = std::visit ([] (const auto &p) { return p.raw (); }, image.pixels);
  const std::unique_ptr<avifImage, decltype (&avifImageDestroy)> frame (
      avifImageCreate (pixels->dim[0].extent, pixels->dim[1].extent,
                       sample_bits (image.depth), format),
      avifImageDestroy);
  if (!frame)
    throw std::bad_alloc ();
  const auto tags = yuv_tags (image, !output.monochrome
                                         && quality == AVIF_QUALITY_LOSSLESS);
  frame->colorPrimaries = tags.primaries;
  frame->transferCharacteristics = tags.transfer;
  frame->matrixCoefficients = tags.matrix;
  frame->yuvRange = AVIF_RANGE_FULL;
  if (image.icc && !output.monochrome)
    {
      const auto bytes = image.icc->bytes ();
      _check (
          avifImageSetProfileICC (frame.get (), bytes.data (), bytes.size ()));
    }
  if (tags.transfer == AVIF_TRANSFER_CHARACTERISTICS_SMPTE2084)
    {
      const auto levels = pq_light (image);
      frame->clli.maxCLL = std::lround (levels.peak);
      frame->clli.maxPALL = std::lround (levels.average);
    }
  const auto &exif = job.packets.exif;
  if (!exif.empty ())
    _check (
        avifImageSetMetadataExif (frame.get (), exif.data (), exif.size ()));
  const auto xmp = job.packets.xmp_bytes ();
  if (!xmp.empty ())
    _check (avifImageSetMetadataXMP (frame.get (), xmp.data (), xmp.size ()));

  avifRGBImage rgb;
  avifRGBImageSetDefaults (&rgb, frame.get ());
  rgb.pixels = pixels->host;
  rgb.rowBytes = pixels->dim[1].stride * pixels->type.bytes ();
  _check (avifImageRGBToYUV (frame.get (), &rgb));
  check_canceled (stop);

  const std::unique_ptr<avifEncoder, decltype (&avifEncoderDestroy)> writer (
      avifEncoderCreate (), avifEncoderDestroy);
  if (!writer)
    throw std::bad_alloc ();
  writer->quality = quality;
  writer->qualityAlpha = AVIF_QUALITY_LOSSLESS;
  writer->speed = output.compression.value_or (
      quality == AVIF_QUALITY_LOSSLESS ? 8 : AVIF_SPEED_FASTEST);
  writer->autoTiling = AVIF_TRUE;
  avifRWData bytes{};
  const std::unique_ptr<avifRWData, decltype (&avifRWDataFree)> release (
      &bytes, avifRWDataFree);
  _check (avifEncoderWrite (writer.get (), frame.get (), &bytes));
  write_bytes (fd, { bytes.data, bytes.size }, stop);
}

extern const encoder avif_encoder{
  _validate, _write, { .xmp = true, .exif = true }, _available
};
}
