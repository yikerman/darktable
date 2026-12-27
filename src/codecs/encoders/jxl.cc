/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"

#include <jxl/encode_cxx.h>

namespace dt
{
static void
_validate (const encoding_job &job)
{
  const auto &output = job.output;
  const auto quality = output.quality.value_or (100);
  const auto effort = output.compression.value_or (7);
  if (job.delivery.model != color_model::rgb || output.mask_name
      || output.discard_alpha || quality < 0 || quality > 100 || effort < 1
      || effort > 10 || output.decoding_speed < 0 || output.decoding_speed > 4
      || (quality == 100 && !output.keep_profile))
    throw std::invalid_argument ("unsupported JPEG XL settings");
}

static void
_check (JxlEncoderStatus status)
{
  if (status != JXL_ENC_SUCCESS)
    throw std::runtime_error ("JPEG XL encoding failed");
}

static void
_write (int fd, const encoded_image &image, const image_buffer *,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  const auto encoder = JxlEncoderMake (nullptr);
  auto *enc = encoder.get ();
  if (!enc)
    throw std::bad_alloc ();
  const auto *pixels
      = std::visit ([] (const auto &p) { return p.raw (); }, image.pixels);
  JxlBasicInfo info;
  JxlEncoderInitBasicInfo (&info);
  info.xsize = pixels->dim[0].extent;
  info.ysize = pixels->dim[1].extent;
  info.bits_per_sample = sample_bits (image.depth);
  info.exponent_bits_per_sample = image.depth == precision::f16   ? 5
                                  : image.depth == precision::f32 ? 8
                                                                  : 0;
  info.num_extra_channels = 1;
  info.alpha_bits = info.bits_per_sample;
  info.alpha_exponent_bits = info.exponent_bits_per_sample;
  info.uses_original_profile = output.keep_profile;
  if (image.cicp && image.cicp->transfer == 16)
    info.intensity_target = pq_light (image).peak;
  _check (JxlEncoderSetBasicInfo (enc, &info));

  if (image.cicp)
    {
      JxlColorEncoding encoding{};
      encoding.color_space = JXL_COLOR_SPACE_RGB;
      encoding.white_point = JXL_WHITE_POINT_D65;
      encoding.primaries
          = image.cicp->primaries == 12
                ? JXL_PRIMARIES_P3
                : static_cast<JxlPrimaries> (image.cicp->primaries);
      encoding.transfer_function
          = static_cast<JxlTransferFunction> (image.cicp->transfer);
      encoding.rendering_intent
          = static_cast<JxlRenderingIntent> (image.intent);
      _check (JxlEncoderSetColorEncoding (enc, &encoding));
    }
  else
    {
      const auto profile = image.icc->bytes ();
      _check (JxlEncoderSetICCProfile (enc, profile.data (), profile.size ()));
    }
  const auto &packets = job.packets;
  if (!packets.exif.empty () || !packets.xmp.empty ())
    _check (JxlEncoderUseBoxes (enc));
  if (!packets.exif.empty ())
    {
      // four-byte offset from the end of the offset field to the TIFF header
      std::vector<std::uint8_t> exif (4);
      exif.append_range (packets.exif);
      _check (JxlEncoderAddBox (enc, "Exif", exif.data (), exif.size (),
                                JXL_FALSE));
    }
  if (!packets.xmp.empty ())
    _check (JxlEncoderAddBox (enc, "xml ", packets.xmp_bytes ().data (),
                              packets.xmp.size (), JXL_FALSE));

  auto *settings = JxlEncoderFrameSettingsCreate (enc, nullptr);
  if (!settings)
    throw std::bad_alloc ();
  const int quality = output.quality.value_or (100);
  _check (JxlEncoderFrameSettingsSetOption (settings,
                                            JXL_ENC_FRAME_SETTING_EFFORT,
                                            output.compression.value_or (7)));
  _check (JxlEncoderFrameSettingsSetOption (
      settings, JXL_ENC_FRAME_SETTING_DECODING_SPEED, output.decoding_speed));
  _check (JxlEncoderFrameSettingsSetOption (
      settings, JXL_ENC_FRAME_SETTING_KEEP_INVISIBLE, 1));
  if (quality == 100)
    _check (JxlEncoderSetFrameLossless (settings, JXL_TRUE));
  else
    {
      _check (JxlEncoderSetFrameDistance (
          settings, JxlEncoderDistanceFromQuality (quality)));
      _check (JxlEncoderSetExtraChannelDistance (settings, 0, 0));
    }
  if (image.depth == precision::u10 || image.depth == precision::u12)
    {
      const JxlBitDepth bits{ JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0 };
      _check (JxlEncoderSetFrameBitDepth (settings, &bits));
    }
  const auto type = floating_point (image.depth)   ? JXL_TYPE_FLOAT
                    : image.depth == precision::u8 ? JXL_TYPE_UINT8
                                                   : JXL_TYPE_UINT16;
  const JxlPixelFormat format{ 4, type, JXL_NATIVE_ENDIAN, 0 };
  check_canceled (stop);
  _check (JxlEncoderAddImageFrame (settings, &format, pixels->host,
                                   pixels->size_in_bytes ()));
  JxlEncoderCloseInput (enc);
  std::array<std::uint8_t, 65536> chunk;
  for (;;)
    {
      check_canceled (stop);
      auto *next = chunk.data ();
      auto size = chunk.size ();
      const auto status = JxlEncoderProcessOutput (enc, &next, &size);
      if (status != JXL_ENC_NEED_MORE_OUTPUT)
        _check (status);
      write_bytes (fd, { chunk.data (), chunk.size () - size }, stop);
      if (status == JXL_ENC_SUCCESS)
        break;
    }
}

extern const encoder jxl_encoder{ _validate,
                                  _write,
                                  { .xmp = true, .exif = true } };
}
