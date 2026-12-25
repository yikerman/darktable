/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "dt_hl_unpack_rgbe_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace dt
{
namespace
{
bool
_matches (encoded_bytes bytes)
{
  return (bytes.size () >= 10
          && !std::memcmp (bytes.data (), "#?RADIANCE", 10))
         || (bytes.size () >= 6 && !std::memcmp (bytes.data (), "#?RGBE", 6));
}

std::string_view
_line (encoded_bytes &bytes)
{
  const auto *p = static_cast<const std::uint8_t *> (
      std::memchr (bytes.data (), '\n', bytes.size ()));
  if (!p)
    throw std::invalid_argument ("incomplete RGBE header");
  const auto n = std::size_t (p - bytes.data ());
  std::string_view line (reinterpret_cast<const char *> (bytes.data ()), n);
  bytes = bytes.subspan (n + 1);
  if (line.ends_with ('\r'))
    line.remove_suffix (1);
  return line;
}

void
_row (encoded_bytes &bytes, std::uint8_t *dst, int width)
{
  if (bytes.size () < 4)
    throw std::invalid_argument ("missing RGBE scanline");
  if (width < 8 || width > 32767 || bytes[0] != 2 || bytes[1] != 2
      || bytes[2] & 128)
    {
      const auto count = std::size_t (width) * 4;
      if (bytes.size () < count)
        throw std::invalid_argument ("incomplete RGBE scanline");
      std::memcpy (dst, bytes.data (), count);
      bytes = bytes.subspan (count);
      return;
    }
  if (((bytes[2] << 8) | bytes[3]) != width)
    throw std::invalid_argument ("invalid RGBE row width");
  bytes = bytes.subspan (4);
  for (int c = 0; c < 4; ++c)
    for (int i = 0; i < width;)
      {
        if (bytes.size () < 2)
          throw std::invalid_argument ("incomplete RGBE run");
        const bool repeated = bytes[0] > 128;
        const int n = repeated ? bytes[0] - 128 : bytes[0];
        if (!n || i + n > width
            || (!repeated && bytes.size () <= std::size_t (n)))
          throw std::invalid_argument ("invalid RGBE run");
        for (int k = 0; k < n; ++k)
          dst[4 * i++ + c] = bytes[repeated ? 1 : k + 1];
        bytes = bytes.subspan (repeated ? 2 : n + 1);
      }
}

decoded_image
_read (const decode_context &ctx)
{
  auto bytes = ctx.bytes ();
  const auto magic = _line (bytes);
  if (magic != "#?RADIANCE" && magic != "#?RGBE")
    throw std::invalid_argument ("invalid RGBE header");
  std::array<double, 8> xy{ .640, .330, .290, .600, .150, .060, .333, .333 };
  bool format = false;
  for (;;)
    {
      const auto line = _line (bytes);
      if (line.empty ())
        break;
      if (line == "FORMAT=32-bit_rle_rgbe")
        format = true;
      if (line.starts_with ("PRIMARIES="))
        {
          std::istringstream in{ std::string (line.substr (10)) };
          in.imbue (std::locale::classic ());
          for (auto &v : xy)
            if (!(in >> v))
              throw std::invalid_argument ("invalid RGBE primaries");
        }
    }
  int width, height;
  std::string x, y;
  std::istringstream in{ std::string (_line (bytes)) };
  if (!format || !(in >> y >> height >> x >> width) || (x != "+X" && x != "-X")
      || (y != "+Y" && y != "-Y"))
    throw std::invalid_argument ("unsupported RGBE layout");
  auto facts = ctx.facts (image_decoder::rgbe, width, height);
  facts.exif_orientation
      = y == "-Y" ? (x == "+X" ? 1 : 2) : (x == "+X" ? 4 : 3);
  facts.embedded_profile = input_profile (xy, 1.);
  ctx.admit_rgb (facts.full, std::size_t (width) * height * 4
                                 + facts.embedded_profile->bytes ().size ());
  auto encoded = Halide::Runtime::Buffer<std::uint8_t>::make_interleaved (
      width, height, 4);
  for (int row = 0; row < height; ++row)
    _row (bytes, &encoded (0, row, 0), width);
  encoded.set_host_dirty ();
  auto image = image_buffer::allocate (
      facts.full, { color_model::rgb, channel_role::alpha });
  if (dt_hl_unpack_rgbe_cpu (encoded.raw_buffer (), image.raw ()))
    throw std::runtime_error ("RGBE unpack failed");
  return ctx.finish_rgb (std::move (facts), std::move (image));
}
}

extern const decoder rgbe_decoder{ _matches, _read };
}
