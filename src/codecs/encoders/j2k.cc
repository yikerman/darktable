/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/encoders/stream.h"
#include "dt_hl_jp2_u16_cpu.h"
#include "dt_hl_jp2_u8_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <openjpeg.h>

namespace dt
{
static void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const auto &target = job.delivery;
  const auto depth = job.depth;
  const int quality = o.quality.value_or (95);
  // OpenJPEG 2.5.4 omits the fourth component's opacity designation with an
  // ICC profile
  if (target.model != color_model::rgb
      || dt_colorspaces_hdr_transfer (target.settings.type)
      || (depth != precision::u8 && depth != precision::u10
          && depth != precision::u12 && depth != precision::u16)
      || !o.discard_alpha || o.mask_name || o.compression || quality < 1
      || quality > 100 || o.cinema < cinema_preset::none
      || o.cinema > cinema_preset::cinema4k_24
      || job.packets.xmp.size () > UINT32_MAX - 24
      || job.packets.exif.size () > UINT32_MAX - 24
      || job.packets.iptc.size () > UINT32_MAX - 24)
    throw std::invalid_argument ("unsupported JPEG 2000 output");
  if (o.cinema != cinema_preset::none)
    {
      const auto &r = job.region;
      const int scale = o.cinema == cinema_preset::cinema4k_24 ? 2 : 1;
      if (depth != precision::u12 || r.width > 2048 * scale
          || r.height > 1080 * scale
          || (r.width != 2048 * scale && r.height != 1080 * scale)
          || r.width < 32 || r.height < 32)
        throw std::invalid_argument (
            "incompatible cinema resolution or precision");
    }
}

static void
_metadata (int fd, const metadata_packets &packets, std::stop_token stop)
{
  const auto box = [&] (std::span<const char, 17> uuid,
                        std::span<const std::uint8_t> payload)
    {
      if (payload.empty ())
        return;
      const auto length = std::uint32_t (24 + payload.size ());
      std::array<std::uint8_t, 24> header{ std::uint8_t (length >> 24),
                                           std::uint8_t (length >> 16),
                                           std::uint8_t (length >> 8),
                                           std::uint8_t (length),
                                           'u',
                                           'u',
                                           'i',
                                           'd' };
      std::copy_n (uuid.begin (), 16, header.begin () + 8);
      write_bytes (fd, header, stop);
      write_bytes (fd, payload, stop);
    };
  box ("JpgTiffExif->JP2", packets.exif);
  box ("\x33\xc7\xa4\xd2\xb8\x1d\x47\x23\xa0\xba\xf1\xa3\xe0\x97\xad\x38",
       packets.iptc);
  box ("\xbe\x7a\xcf\xcb\x97\xa9\x42\xe8\x9c\x71\x99\x94\x91\xe3\xaf\xac",
       packets.xmp_bytes ());
}

static void
_write (int fd, const encoded_image &image, const image_buffer *,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  auto *pixels
      = std::visit ([] (const auto &p) { return p.raw (); }, image.pixels);
  const int width = pixels->dim[0].extent, height = pixels->dim[1].extent;
  opj_image_cmptparm_t channels[3]{};
  for (auto &c : channels)
    {
      c.dx = c.dy = 1;
      c.w = width;
      c.h = height;
      c.prec = sample_bits (image.depth);
    }
  const std::unique_ptr<opj_image_t, decltype (&opj_image_destroy)> frame (
      opj_image_create (3, channels, OPJ_CLRSPC_SRGB), opj_image_destroy);
  if (!frame)
    throw std::bad_alloc ();
  frame->x1 = width;
  frame->y1 = height;
  const auto split
      = image.depth == precision::u8 ? dt_hl_jp2_u8_cpu : dt_hl_jp2_u16_cpu;
  for (int c = 0; c < 3; ++c)
    {
      check_canceled (stop);
      Halide::Runtime::Buffer<OPJ_INT32, 2> plane (frame->comps[c].data, width,
                                                   height);
      if (split (pixels, c, plane.raw_buffer ()))
        throw std::runtime_error ("cannot prepare JPEG 2000 component");
    }
  const auto icc = image.icc->bytes ();
  frame->icc_profile_len = icc.size ();
  frame->icc_profile_buf = static_cast<OPJ_BYTE *> (std::malloc (icc.size ()));
  if (!frame->icc_profile_buf)
    throw std::bad_alloc ();
  std::memcpy (frame->icc_profile_buf, icc.data (), icc.size ());

  opj_cparameters_t p;
  opj_set_default_encoder_parameters (&p);
  p.tcp_numlayers = 1;
  p.cp_disto_alloc = 1;
  p.tcp_rates[0] = 101 - output.quality.value_or (95);
  p.numresolution
      = std::min (6, std::bit_width (unsigned (std::min (width, height))));
  p.tcp_mct = 1;
  if (output.cinema != cinema_preset::none)
    {
      const bool fast = output.cinema == cinema_preset::cinema2k_48;
      p.rsiz = output.cinema == cinema_preset::cinema4k_24
                   ? OPJ_PROFILE_CINEMA_4K
                   : OPJ_PROFILE_CINEMA_2K;
      p.max_cs_size = fast ? OPJ_CINEMA_48_CS : OPJ_CINEMA_24_CS;
      p.max_comp_size = fast ? OPJ_CINEMA_48_COMP : OPJ_CINEMA_24_COMP;
    }
  const std::unique_ptr<opj_codec_t, decltype (&opj_destroy_codec)> codec (
      opj_create_compress (OPJ_CODEC_JP2), opj_destroy_codec);
  const std::unique_ptr<opj_stream_t, decltype (&opj_stream_destroy)> stream (
      opj_stream_default_create (OPJ_FALSE), opj_stream_destroy);
  if (!codec || !stream)
    throw std::bad_alloc ();
  const auto file = encoder_stream (fd);
  opj_stream_set_user_data (stream.get (), file.get (), nullptr);
  opj_stream_set_write_function (
      stream.get (),
      [] (void *data, OPJ_SIZE_T n, void *user)
        {
          return std::fwrite (data, 1, n, static_cast<FILE *> (user)) == n
                     ? n
                     : OPJ_SIZE_T (-1);
        });
  opj_stream_set_skip_function (stream.get (),
                                [] (OPJ_OFF_T n, void *user)
                                  {
                                    return fseeko (static_cast<FILE *> (user),
                                                   n, SEEK_CUR)
                                               ? OPJ_OFF_T (-1)
                                               : n;
                                  });
  opj_stream_set_seek_function (
      stream.get (),
      [] (OPJ_OFF_T n, void *user)
        {
          return OPJ_BOOL (fseeko (static_cast<FILE *> (user), n, SEEK_SET)
                           == 0);
        });
  if (!opj_setup_encoder (codec.get (), &p, frame.get ())
      || !opj_start_compress (codec.get (), frame.get (), stream.get ())
      || !opj_encode (codec.get (), stream.get ())
      || !opj_end_compress (codec.get (), stream.get ())
      || fflush (file.get ()) || fseeko (file.get (), 0, SEEK_END))
    throw std::runtime_error ("JPEG 2000 encoding failed");
  _metadata (fd, job.packets, stop);
}

extern const encoder j2k_encoder{
  _validate, _write, { .xmp = true, .exif = true, .iptc = true }
};
}
