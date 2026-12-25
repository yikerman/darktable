/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "dt_hl_unpack_j2k_cmyk_cpu.h"
#include "dt_hl_unpack_j2k_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <climits>
#include <cstring>
#include <openjpeg.h>
#include <stdexcept>

namespace dt
{
namespace
{
bool
_matches (encoded_bytes b)
{
  return (b.size () >= 4 && !std::memcmp (b.data (), "\xff\x4f\xff\x51", 4))
         || (b.size () >= 12
             && !std::memcmp (b.data (),
                              "\0\0\0\x0c"
                              "jP  \r\n\x87\n",
                              12));
}

struct reader
{
  encoded_bytes bytes;
  std::size_t pos = 0;

  void
  bind (opj_stream_t *stream)
  {
    opj_stream_set_user_data (stream, this, nullptr);
    opj_stream_set_user_data_length (stream, bytes.size ());
    opj_stream_set_read_function (
        stream,
        [] (void *dst, OPJ_SIZE_T size, void *user)
          {
            auto &r = *static_cast<reader *> (user);
            const auto n = std::min (size, r.bytes.size () - r.pos);
            if (!n)
              return OPJ_SIZE_T (-1);
            std::memcpy (dst, r.bytes.data () + r.pos, n);
            r.pos += n;
            return n;
          });
    opj_stream_set_skip_function (
        stream,
        [] (OPJ_OFF_T n, void *user)
          {
            auto &r = *static_cast<reader *> (user);
            if (n < -OPJ_OFF_T (r.pos)
                || n > OPJ_OFF_T (r.bytes.size () - r.pos))
              return OPJ_OFF_T (-1);
            r.pos += n;
            return n;
          });
    opj_stream_set_seek_function (
        stream,
        [] (OPJ_OFF_T pos, void *user)
          {
            auto &r = *static_cast<reader *> (user);
            if (pos < 0 || std::size_t (pos) > r.bytes.size ())
              return OPJ_FALSE;
            r.pos = pos;
            return OPJ_TRUE;
          });
  }
};

// OpenJPEG reads the profile after sample allocation and skips EXIF UUIDs
void
_boxes (encoded_bytes bytes, auto visit)
{
  const auto integer = [] (encoded_bytes b)
    {
      std::uint64_t n = 0;
      for (auto x : b)
        n = n * 256 + x;
      return n;
    };
  while (!bytes.empty ())
    {
      if (bytes.size () < 8)
        throw std::invalid_argument ("truncated JP2 box");
      auto size = integer (bytes.first (4));
      const std::size_t header = size == 1 ? 16 : 8;
      if (bytes.size () < header)
        throw std::invalid_argument ("truncated JP2 box");
      if (size == 1)
        size = integer (bytes.subspan (8, 8));
      else if (!size)
        size = bytes.size ();
      if (size < header || size > bytes.size ())
        throw std::invalid_argument ("invalid JP2 box size");
      visit (std::string_view (
                 reinterpret_cast<const char *> (bytes.data () + 4), 4),
             bytes.subspan (header, size - header));
      bytes = bytes.subspan (size);
    }
}

std::size_t
_metadata (input_facts &facts, encoded_bytes b)
{
  std::size_t profile = 0;
  _boxes (b,
          [&] (std::string_view type, encoded_bytes box)
            {
              if (type == "uuid" && box.size () >= 16
                  && !std::memcmp (box.data (), "JpgTiffExif->JP2", 16))
                read_exif (facts, box.subspan (16));
              if (type != "jp2h")
                return;
              _boxes (box,
                      [&] (std::string_view tag, encoded_bytes data)
                        {
                          if (tag == "pclr" && data.size () >= 3
                              && data[2] > 4)
                            throw std::invalid_argument (
                                "unsupported JP2 palette");
                          if (tag == "colr" && !data.empty () && data[0] != 1)
                            {
                              if (data[0] != 2 || data.size () <= 3)
                                throw std::invalid_argument (
                                    "unsupported JP2 color specification");
                              profile = data.size () - 3;
                            }
                        });
            });
  return profile;
}

decoded_image
_read (const decode_context &ctx)
{
  reader file{ ctx.bytes () };
  const bool jp2 = file.bytes.front () == 0;
  const std::unique_ptr<opj_codec_t, decltype (&opj_destroy_codec)> codec (
      opj_create_decompress (jp2 ? OPJ_CODEC_JP2 : OPJ_CODEC_J2K),
      opj_destroy_codec);
  const std::unique_ptr<opj_stream_t, decltype (&opj_stream_destroy)> stream (
      opj_stream_default_create (OPJ_TRUE), opj_stream_destroy);
  if (!codec || !stream)
    throw std::bad_alloc ();
  file.bind (stream.get ());
  opj_dparameters_t options;
  opj_set_default_decoder_parameters (&options);
  opj_image_t *header = nullptr;
  const bool ok = opj_setup_decoder (codec.get (), &options)
                  && opj_decoder_set_strict_mode (codec.get (), OPJ_TRUE)
                  && opj_read_header (stream.get (), codec.get (), &header);
  const std::unique_ptr<opj_image_t, decltype (&opj_image_destroy)> image (
      header, opj_image_destroy);
  if (!ok || !image || !image->numcomps || image->numcomps > 4
      || image->x1 <= image->x0 || image->y1 <= image->y0
      || image->x1 > INT_MAX || image->y1 > INT_MAX)
    throw std::invalid_argument ("invalid JPEG 2000 header");
  const int width = image->x1 - image->x0, height = image->y1 - image->y0;
  auto facts = ctx.facts (image_decoder::j2k, width, height);
  const auto profile = jp2 ? _metadata (facts, file.bytes) : 0;
  const auto count = std::size_t (width) * height;
  // palette expansion can produce four planes from a single index plane
  ctx.admit_rgb (facts.full,
                 count * 4 * (sizeof (OPJ_INT32) + sizeof (std::uint16_t))
                     + 2 * profile);
  if (!opj_decode (codec.get (), stream.get (), image.get ())
      || !opj_end_decompress (codec.get (), stream.get ())
      || image->icc_profile_len != profile
      || bool (image->icc_profile_buf) != bool (profile))
    throw std::invalid_argument ("invalid JPEG 2000 data");
  if (profile)
    facts.embedded_profile.emplace (
        encoded_bytes{ image->icc_profile_buf, profile });

  const auto n = image->numcomps;
  if (!n || n > 4)
    throw std::invalid_argument ("unsupported JPEG 2000 channel count");
  const auto *p = image->comps;
  const int alpha = p[n - 1].alpha;
  const auto channels = n - (alpha != 0);
  const auto space = image->color_space;
  const bool sycc = space == OPJ_CLRSPC_SYCC;
  const bool ink = channels == 4;
  if (alpha > 2 || (channels != 1 && channels != 3 && !ink)
      || (jp2 && !profile
          && (space == OPJ_CLRSPC_UNKNOWN || space == OPJ_CLRSPC_UNSPECIFIED))
      || (space == OPJ_CLRSPC_GRAY && channels != 1)
      || (space == OPJ_CLRSPC_CMYK && !ink)
      || ((space == OPJ_CLRSPC_SRGB || sycc) && channels != 3)
      || space == OPJ_CLRSPC_EYCC)
    throw std::invalid_argument ("unsupported JPEG 2000 color layout");

  const unsigned dx = sycc ? p[1].dx : 1, dy = sycc ? p[1].dy : 1;
  if ((dx != 1 && dx != 2) || (dy != 1 && dy != 2))
    throw std::invalid_argument ("unsupported JPEG 2000 chroma subsampling");
  const unsigned x0 = image->x0 % dx, y0 = image->y0 % dy;
  const unsigned indices[]{ 0, channels == 1 ? 0u : 1u,
                            channels == 1 ? 0u : 2u,
                            alpha || ink ? n - 1 : 0u };
  Halide::Runtime::Buffer<OPJ_INT32, 2> planes[4];
  int bias[4];
  float scale[4];
  for (unsigned i = 0; i < 4; ++i)
    {
      const bool chroma = sycc && (i == 1 || i == 2);
      const auto &c = p[indices[i]];
      const unsigned w = chroma ? (width - x0 + dx - 1) / dx : width;
      const unsigned h = chroma ? (height - y0 + dy - 1) / dy : height;
      if (!c.data || !c.prec || c.prec > 16 || !w || !h || c.w != w || c.h != h
          || c.dx != (chroma ? dx : 1) || c.dy != (chroma ? dy : 1)
          || (i != 3 && c.alpha))
        throw std::invalid_argument ("unsupported JPEG 2000 component");
      planes[i] = Halide::Runtime::Buffer<OPJ_INT32, 2> (c.data, w, h);
      planes[i].set_host_dirty ();
      bias[i] = (int (c.sgnd) - int (chroma)) * (1 << (c.prec - 1));
      scale[i] = 1.f / ((1 << c.prec) - 1);
    }
  const auto unpack = [&] (halide_buffer_t *output)
    {
      const auto kernel
          = ink ? dt_hl_unpack_j2k_cmyk_cpu : dt_hl_unpack_j2k_cpu;
      if (kernel (planes[0].raw_buffer (), planes[1].raw_buffer (),
                  planes[2].raw_buffer (), planes[3].raw_buffer (), bias[0],
                  bias[1], bias[2], bias[3], scale[0], scale[1], scale[2],
                  scale[3], dx, dy, x0, y0, sycc, alpha, output))
        throw std::runtime_error ("JPEG 2000 unpack failed");
    };
  if (ink)
    {
      auto cmyk = Halide::Runtime::Buffer<std::uint16_t>::make_interleaved (
          width, height, 4);
      unpack (cmyk.raw_buffer ());
      return ctx.finish_cmyk (std::move (facts), cmyk.data (), 16, false);
    }
  auto rgba = image_buffer::allocate (
      facts.full, { color_model::rgb, channel_role::alpha });
  unpack (rgba.raw ());
  return ctx.finish_rgb (std::move (facts), std::move (rgba),
                         DT_COLORSPACE_SRGB);
}
}

extern const decoder j2k_decoder{ _matches, _read };
}
