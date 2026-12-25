/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"

#include <cstring>
#include <stdexcept>
#include <webp/decode.h>
#include <webp/mux.h>

namespace dt
{
namespace
{
bool
_matches (encoded_bytes b)
{
  return b.size () >= 12 && !std::memcmp (b.data (), "RIFF", 4)
         && !std::memcmp (b.data () + 8, "WEBP", 4);
}

decoded_image
_read (const decode_context &ctx)
{
  const auto b = ctx.bytes ();
  const auto length
      = b[4] | b[5] << 8 | b[6] << 16 | std::uint32_t (b[7]) << 24;
  WebPBitstreamFeatures features{};
  if (length != b.size () - 8
      || WebPGetFeatures (b.data (), b.size (), &features) != VP8_STATUS_OK)
    throw std::invalid_argument ("invalid WebP header");
  if (features.has_animation)
    throw std::invalid_argument ("animated WebP input is unsupported");
  auto facts
      = ctx.facts (image_decoder::webp, features.width, features.height);

  const WebPData data{ b.data (), b.size () };
  const std::unique_ptr<WebPMux, decltype (&WebPMuxDelete)> file (
      WebPMuxCreate (&data, 0), WebPMuxDelete);
  if (!file)
    throw std::invalid_argument ("invalid WebP container");
  const auto chunk = [&] (const char *name) -> encoded_bytes
    {
      WebPData bytes;
      const auto status = WebPMuxGetChunk (file.get (), name, &bytes);
      if (status == WEBP_MUX_NOT_FOUND)
        return {};
      if (status != WEBP_MUX_OK || !bytes.size)
        throw std::invalid_argument ("invalid WebP metadata");
      return { bytes.bytes, bytes.size };
    };
  const auto icc = chunk ("ICCP");
  const auto size = std::size_t (features.width) * features.height * 4;
  ctx.admit_rgb (facts.full, size + icc.size ());
  if (!icc.empty ())
    facts.embedded_profile.emplace (icc);
  if (const auto exif = chunk ("EXIF"); !exif.empty ())
    read_exif (facts, exif);

  std::vector<std::uint8_t> rgba (size);
  if (!WebPDecodeRGBAInto (b.data (), b.size (), rgba.data (), size,
                           4 * features.width))
    throw std::invalid_argument ("invalid WebP bitstream");
  auto image = unpack_samples<std::uint8_t> (facts.full, rgba, 4, 1.f / 255);
  return ctx.finish_rgb (std::move (facts), std::move (image),
                         DT_COLORSPACE_SRGB);
}
}

extern const decoder webp_decoder{ _matches, _read };
}
