/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace dt
{
namespace
{
constexpr std::string_view spaces = " \t\r\n\v\f";
bool
_matches (encoded_bytes b)
{
  return b.size () >= 3 && b[0] == 'P'
         && std::string_view ("1234567Ff").find (char (b[1])) != spaces.npos
         && spaces.find (char (b[2])) != spaces.npos;
}

struct stream
{
  std::string_view remaining;

  explicit stream (encoded_bytes bytes)
      : remaining (std::bit_cast<const char *> (bytes.data () + 2),
                   bytes.size () - 2)
  {
  }

  std::string_view
  token ()
  {
    while (!remaining.empty ())
      {
        if (remaining.front () == '#')
          remaining.remove_prefix (
              std::min (remaining.find ('\n'), remaining.size ()));
        else if (spaces.find (remaining.front ()) != spaces.npos)
          remaining.remove_prefix (1);
        else
          break;
      }
    const auto n = std::min (remaining.find_first_of (" \t\r\n\v\f#"),
                             remaining.size ());
    if (!n)
      throw std::invalid_argument ("missing Netpbm field");
    const auto word = remaining.substr (0, n);
    remaining.remove_prefix (n);
    return word;
  }

  template <typename T>
  T
  number ()
  {
    T value{};
    auto word = token ();
    if (word.starts_with ('+'))
      word.remove_prefix (1);
    const auto end = word.data () + word.size ();
    const auto [stop, error] = std::from_chars (word.data (), end, value);
    if (error != std::errc{} || stop != end)
      throw std::invalid_argument ("invalid Netpbm number");
    return value;
  }

  encoded_bytes
  raster (std::size_t size)
  {
    // consume the header delimiter only. white space and '#' are valid
    // samples.
    if (remaining.empty () || spaces.find (remaining.front ()) == spaces.npos)
      throw std::invalid_argument ("missing Netpbm separator");
    remaining.remove_prefix (remaining.starts_with ("\r\n") ? 2 : 1);
    if (remaining.size () < size)
      throw std::invalid_argument ("incomplete Netpbm raster");
    return { reinterpret_cast<const std::uint8_t *> (remaining.data ()),
             size };
  }
};

struct pfm_header
{
  int width, height;
  float scale;
  int orientation;
};

pfm_header
_header (stream &s)
{
  const auto width = s.number<int> ();
  const bool photoshop
      = s.remaining.starts_with ('\n') || s.remaining.starts_with ("\r\n");
  const auto height = s.number<int> ();
  const auto scale = s.number<float> ();
  if (!std::isfinite (scale) || scale == 0)
    throw std::invalid_argument ("invalid PFM scale");
  // Photoshop's separate width and height lines accompany top-down data
  // (common/pfm.c:96-113)
  return { width, height, scale, photoshop ? 1 : 4 };
}

image_buffer
_pfm (stream &s, pixel_rect full, int channels, float scale,
      const decode_admission &admit)
{
  const auto n = std::size_t (full.width) * full.height * channels;
  admit_rgb_samples (full, n * sizeof (float), admit);
  const auto bytes = s.raster (n * sizeof (float));
  std::vector<float> samples (n);
  std::memcpy (samples.data (), bytes.data (), bytes.size ());
  if ((scale < 0) != (std::endian::native == std::endian::little))
    for (float &sample : samples)
      sample = std::bit_cast<float> (
          __builtin_bswap32 (std::bit_cast<std::uint32_t> (sample)));
  return unpack_samples<float> (full, samples, channels, std::abs (scale));
}

decoded_image
_read (const decode_context &ctx)
{
  const auto bytes = ctx.bytes ();
  stream s (bytes);
  const char type = bytes[1];
  if (type == 'F' || type == 'f')
    {
      const auto h = _header (s);
      auto f = ctx.facts (image_decoder::pfm, h.width, h.height);
      f.exif_orientation = h.orientation;
      auto pixels = _pfm (s, f.full, type == 'F' ? 3 : 1, h.scale, ctx.admit);
      return ctx.finish_rgb (std::move (f), std::move (pixels));
    }

  int width = 0, height = 0, channels = 0, max = 0;
  if (type == '7')
    {
      std::string_view tuple;
      for (;;)
        {
          const auto key = s.token ();
          if (key == "ENDHDR")
            break;
          if (key == "WIDTH")
            width = s.number<int> ();
          else if (key == "HEIGHT")
            height = s.number<int> ();
          else if (key == "DEPTH")
            channels = s.number<int> ();
          else if (key == "MAXVAL")
            max = s.number<int> ();
          else if (key == "TUPLTYPE")
            tuple = s.token ();
          else
            throw std::invalid_argument ("unknown PAM field");
        }
      constexpr std::string_view types[]{ "", "GRAYSCALE", "GRAYSCALE_ALPHA",
                                          "RGB", "RGB_ALPHA" };
      if (channels < 1 || channels > 4
          || (!tuple.empty () && tuple != types[channels]
              && !(channels == 1 && tuple == "BLACKANDWHITE")
              && !(channels == 2 && tuple == "BLACKANDWHITE_ALPHA")))
        throw std::invalid_argument ("unsupported PAM tuple");
    }
  else
    {
      width = s.number<int> ();
      height = s.number<int> ();
      channels = type == '6' || type == '3' ? 3 : 1;
      max = type == '1' || type == '4' ? 1 : s.number<int> ();
    }
  if (max <= 0 || max > 65535)
    throw std::invalid_argument ("invalid Netpbm depth");
  auto f = ctx.facts (image_decoder::pnm, width, height);
  const auto n = std::size_t (width) * height * channels;
  ctx.admit_rgb (f.full, n * sizeof (std::uint16_t));
  auto decode = [&]
    {
      if (type > '4' && max < 256)
        {
          const auto packed = s.raster (n);
          if (max != 255
              && std::ranges::any_of (packed,
                                      [max] (auto v) { return v > max; }))
            throw std::invalid_argument (
                "Netpbm sample exceeds declared depth");
          return unpack_samples<std::uint8_t> (f.full, packed, channels,
                                               1.f / max);
        }
      std::vector<std::uint16_t> samples (n);
      if (type == '4')
        {
          const auto stride = std::size_t (width + 7) / 8;
          const auto bits = s.raster (stride * height);
          for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
              samples[y * width + x]
                  = (bits[y * stride + x / 8] >> (7 - x % 8)) & 1;
        }
      else if (type == '1')
        {
          std::size_t i = 0;
          while (i < n)
            for (const auto bit : s.token ())
              {
                if (i == n || (bit != '0' && bit != '1'))
                  throw std::invalid_argument ("invalid PBM sample");
                samples[i++] = bit - '0';
              }
        }
      else if (type <= '3')
        for (auto &sample : samples)
          sample = s.number<std::uint16_t> ();
      else
        {
          const auto packed = s.raster (2 * n);
          for (std::size_t i = 0; i < n; ++i)
            samples[i] = (packed[2 * i] << 8) | packed[2 * i + 1];
        }
      if (std::ranges::any_of (samples, [max] (auto v) { return v > max; }))
        throw std::invalid_argument ("Netpbm sample exceeds declared depth");
      return unpack_samples<std::uint16_t> (
          f.full, samples, channels, 1.f / max,
          { .invert_gray = type == '1' || type == '4' });
    };
  auto image = decode ();
  return ctx.finish_rgb (std::move (f), std::move (image), DT_COLORSPACE_SRGB);
}
}

image_buffer
pfm_channels (encoded_bytes bytes)
{
  if (!_matches (bytes) || (bytes[1] != 'F' && bytes[1] != 'f'))
    throw std::invalid_argument ("expected a PFM file");
  stream s (bytes);
  const auto h = _header (s);
  // a mask uses the sign for byte order only (common/pfm.c:144-192)
  auto pixels = _pfm (s, { 0, 0, h.width, h.height }, bytes[1] == 'F' ? 3 : 1,
                      std::copysign (1.f, h.scale), {});
  return orient_samples (std::move (pixels), h.orientation);
}

extern const decoder netpbm_decoder{ _matches, _read };
}
