/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"

#include <bit>
#include <climits>
#include <cstring>
#include <png.h>
#include <stdexcept>

namespace dt
{
namespace
{
struct png_reader
{
  encoded_bytes bytes;
  png_structp png = nullptr;
  png_infop info = nullptr;
  std::vector<png_bytep> rows;

  ~png_reader () { png_destroy_read_struct (&png, &info, nullptr); }

  void
  open (encoded_bytes source)
  {
    bytes = source;
    png = png_create_read_struct (
        PNG_LIBPNG_VER_STRING, nullptr,
        [] (png_structp p, const char *) { png_longjmp (p, 1); }, nullptr);
    if (!png)
      throw std::bad_alloc ();
    info = png_create_info_struct (png);
    if (!info)
      throw std::bad_alloc ();
    if (setjmp (png_jmpbuf (png)))
      throw std::invalid_argument ("invalid PNG header");
    png_set_read_fn (png, &bytes,
                     [] (png_structp p, png_bytep dst, png_size_t n)
                       {
                         auto &b = *static_cast<encoded_bytes *> (
                             png_get_io_ptr (p));
                         if (n > b.size ())
                           png_error (p, "truncated PNG");
                         std::memcpy (dst, b.data (), n);
                         b = b.subspan (n);
                       });
    png_set_benign_errors (png, 0);
    png_set_crc_action (png, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
    png_read_info (png, info);
    const int type = png_get_color_type (png, info);
    if (type == PNG_COLOR_TYPE_PALETTE)
      png_set_palette_to_rgb (png);
    if (type == PNG_COLOR_TYPE_GRAY && png_get_bit_depth (png, info) < 8)
      png_set_expand_gray_1_2_4_to_8 (png);
    if (png_get_valid (png, info, PNG_INFO_tRNS))
      png_set_tRNS_to_alpha (png);
    if (std::endian::native == std::endian::little
        && png_get_bit_depth (png, info) == 16)
      png_set_swap (png);
    png_set_interlace_handling (png);
    png_read_update_info (png, info);
  }

  // no other locals beside setjmp()
  void
  decode ()
  {
    if (setjmp (png_jmpbuf (png)))
      throw std::invalid_argument ("invalid PNG data");
    png_read_image (png, rows.data ());
    png_read_end (png, info);
  }

  image_buffer
  channels (pixel_rect full)
  {
    return png_get_bit_depth (png, info) == 16 ? read<std::uint16_t> (full)
                                               : read<std::uint8_t> (full);
  }

  template <typename T>
  image_buffer
  read (pixel_rect r)
  {
    const int channels = png_get_channels (png, info);
    const auto stride = std::size_t (r.width) * channels;
    if (stride * sizeof (T) != png_get_rowbytes (png, info))
      throw std::invalid_argument ("invalid PNG stride");
    std::vector<T> samples (stride * r.height);
    rows.resize (r.height);
    for (int i = 0; i < r.height; ++i)
      rows[i] = reinterpret_cast<png_bytep> (&samples[i * stride]);
    decode ();
    return unpack_samples<T> (r, samples, channels,
                              1.f / std::numeric_limits<T>::max ());
  }
};

bool
_matches (encoded_bytes b)
{
  return b.size () >= 8 && png_sig_cmp (b.data (), 0, 8) == 0;
}

decoded_image
_read (const decode_context &ctx)
{
  png_reader file;
  file.open (ctx.bytes ());
  const auto png = file.png;
  const auto info = file.info;
  auto facts = ctx.facts (image_decoder::png, png_get_image_width (png, info),
                          png_get_image_height (png, info));

  png_uint_32 length = 0;
  png_bytep profile = nullptr;
  png_charp name = nullptr;
  png_get_iCCP (png, info, &name, nullptr, &profile, &length);
  const auto height = std::size_t (facts.full.height);
  ctx.admit_rgb (
      facts.full,
      length + height * (sizeof (png_bytep) + png_get_rowbytes (png, info)));
  auto encoding = DT_COLORSPACE_SRGB;
  png_byte p, t, m, range;
  if (png_get_cICP (png, info, &p, &t, &m, &range))
    {
      if (m || !range)
        throw std::invalid_argument ("expected full-range RGB in PNG");
      encoding = input_cicp (p, t);
      facts.cicp = encoding;
    }
  else if (profile)
    facts.embedded_profile.emplace (encoded_bytes{ profile, length });
  else if (!png_get_valid (png, info, PNG_INFO_sRGB))
    {
      double gamma;
      std::array<double, 8> xy{ .64, .33, .30, .60, .15, .06, .31271, .32902 };
      const bool tagged
          = png_get_cHRM (png, info, &xy[6], &xy[7], &xy[0], &xy[1], &xy[2],
                          &xy[3], &xy[4], &xy[5]);
      if (png_get_gAMA (png, info, &gamma))
        facts.embedded_profile = input_profile (xy, 1. / gamma);
      else if (tagged)
        throw std::invalid_argument (
            "PNG chromaticities need a transfer function");
    }
  auto image = file.channels (facts.full);
  png_bytep exif;
  png_uint_32 count;
  if (png_get_eXIf_1 (png, info, &count, &exif))
    read_exif (facts, { exif, count });
  return ctx.finish_rgb (std::move (facts), std::move (image), encoding);
}
}

image_buffer
png_channels (encoded_bytes bytes)
{
  png_reader file;
  file.open (bytes);
  const pixel_rect full{ 0, 0, int (png_get_image_width (file.png, file.info)),
                         int (png_get_image_height (file.png, file.info)) };
  admit_rgb_samples (full);
  return file.channels (full);
}

extern const decoder png_decoder{ _matches, _read };
}
