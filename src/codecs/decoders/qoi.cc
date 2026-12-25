/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"

#define QOI_NO_STDIO
#define QOI_IMPLEMENTATION
#include "codecs/qoi.h"

#include <climits>
#include <cstring>
#include <stdexcept>

namespace dt
{
static bool
_matches (encoded_bytes b)
{
  return b.size () >= 4 && !std::memcmp (b.data (), "qoif", 4);
}

static decoded_image
_read (const decode_context &ctx)
{
  const auto bytes = ctx.bytes ();
  if (bytes.size () < 22 || bytes.size () > INT_MAX
      || std::memcmp (bytes.data () + bytes.size () - sizeof (qoi_padding),
                      qoi_padding, sizeof (qoi_padding)))
    throw std::invalid_argument ("incomplete QOI");
  int p = 4;
  const int width = qoi_read_32 (bytes.data (), &p);
  const int height = qoi_read_32 (bytes.data (), &p);
  auto facts = ctx.facts (image_decoder::qoi, width, height);

  // qoi_decode pads a short stream with its last pixel. verify the number
  // of decoded samples and the end of the last opcode before handing it off.
  auto remaining = std::int64_t (width) * height;
  auto payload = bytes.subspan (
      QOI_HEADER_SIZE, bytes.size () - QOI_HEADER_SIZE - sizeof (qoi_padding));
  while (!payload.empty ())
    {
      const auto op = payload.front ();
      const std::size_t n = op == QOI_OP_RGB                   ? 4
                            : op == QOI_OP_RGBA                ? 5
                            : (op & QOI_MASK_2) == QOI_OP_LUMA ? 2
                                                               : 1;
      remaining
          -= n == 1 && (op & QOI_MASK_2) == QOI_OP_RUN ? (op & 63) + 1 : 1;
      if (payload.size () < n || remaining < 0)
        throw std::invalid_argument ("invalid QOI opcode");
      payload = payload.subspan (n);
    }
  if (remaining)
    throw std::invalid_argument ("truncated QOI");
  const auto samples = std::size_t (width) * height * 4;
  ctx.admit_rgb (facts.full, samples);
  qoi_desc desc{};
  std::unique_ptr<void, decltype (&std::free)> data (
      qoi_decode (bytes.data (), bytes.size (), &desc, 4), std::free);
  if (!data)
    throw std::invalid_argument ("invalid QOI image");
  auto pixels = unpack_samples<std::uint8_t> (
      facts.full, { static_cast<const std::uint8_t *> (data.get ()), samples },
      4, 1.f / 255);
  return ctx.finish_rgb (std::move (facts), std::move (pixels),
                         desc.colorspace == QOI_LINEAR
                             ? DT_COLORSPACE_LIN_REC709
                             : DT_COLORSPACE_SRGB);
}

extern const decoder qoi_decoder{ _matches, _read };
}
