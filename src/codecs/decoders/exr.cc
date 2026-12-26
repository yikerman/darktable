/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"

#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfIO.h>
#include <OpenEXR/ImfInputFile.h>
#include <OpenEXR/ImfOpaqueAttribute.h>
#include <OpenEXR/ImfStandardAttributes.h>
#include <algorithm>
#include <cstring>

namespace dt
{
namespace
{
bool
_matches (encoded_bytes bytes)
{
  return bytes.size () >= 4
         && !std::memcmp (bytes.data (), "\x76\x2f\x31\x01", 4);
}

class stream final : public Imf::IStream
{
  encoded_bytes bytes;
  std::size_t position = 0;

public:
  explicit stream (encoded_bytes data)
      : Imf::IStream ("captured EXR"), bytes (data)
  {
  }
  std::int64_t
  size () override
  {
    return bytes.size ();
  }
  std::uint64_t
  tellg () override
  {
    return position;
  }

  void
  seekg (std::uint64_t offset) override
  {
    if (offset > bytes.size ())
      throw std::invalid_argument ("invalid EXR offset");
    position = offset;
  }

  bool
  read (char *data, int count) override
  {
    if (count < 0 || std::size_t (count) > bytes.size () - position)
      throw std::invalid_argument ("truncated EXR stream");
    std::memcpy (data, bytes.data () + position, count);
    position += count;
    return position < bytes.size ();
  }
};

void
_metadata (input_facts &facts, const Imf::Header &header)
{
  if (Imf::hasCameraMake (header))
    facts.make = Imf::cameraMake (header);
  if (Imf::hasCameraModel (header))
    facts.model = Imf::cameraModel (header);
  // the darktable "blob" has a 32-bit little-endian byte count
  if (const auto *exif
      = header.findTypedAttribute<Imf::OpaqueAttribute> ("exif");
      exif && std::string_view (exif->typeName ()) == "blob")
    {
      if (exif->dataSize () < 4)
        throw std::invalid_argument ("truncated EXR blob");
      const auto *p
          = reinterpret_cast<const std::uint8_t *> (&exif->data ()[0]);
      const auto n
          = p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t (p[3]) << 24);
      if (n != std::uint32_t (exif->dataSize () - 4))
        throw std::invalid_argument ("invalid EXR blob size");
      if (n)
        read_exif (facts, { p + 4, n });
    }
  if (Imf::hasChromaticities (header))
    {
      const auto &c = Imf::chromaticities (header);
      facts.embedded_profile
          = input_profile ({ c.red.x, c.red.y, c.green.x, c.green.y, c.blue.x,
                             c.blue.y, c.white.x, c.white.y },
                           1);
    }
}

decoded_image
_read (const decode_context &ctx)
{
  stream bytes (ctx.bytes ());
  Imf::InputFile file (bytes, 1);
  const auto &header = file.header ();
  // OpenEXR's data window may extend beyond the display window in either
  // direction
  const auto &area = header.dataWindow ();
  auto facts = ctx.facts (image_decoder::exr, area.max.x - area.min.x + 1,
                          area.max.y - area.min.y + 1);
  const auto &channels = header.channels ();
  const char *names[]{ "R", "G", "B", "A" };
  const auto stored
      = [&] (const char *name) { return channels.findChannel (name); };
  if (!stored ("R") || !stored ("G") || !stored ("B"))
    throw std::invalid_argument ("expected RGB EXR channels");
  const bool half = std::ranges::all_of (
      names, [&] (const char *name)
        { return !stored (name) || stored (name)->type == Imf::HALF; });
  const auto n = std::size_t (facts.full.width) * facts.full.height * 4;
  const auto read = [&]<typename T> (T)
    {
      ctx.admit_rgb (facts.full, n * sizeof (T));
      _metadata (facts, header);
      std::vector<T> samples (n);
      Imf::FrameBuffer frame;
      for (int c = 0; c < 4; ++c)
        frame.insert (names[c],
                      Imf::Slice::Make (half ? Imf::HALF : Imf::FLOAT,
                                        samples.data () + c, area,
                                        4 * sizeof (T), 0, 1, 1, 1));
      file.setFrameBuffer (frame);
      file.readPixels (area.min.y, area.max.y);
      return unpack_samples<T> (facts.full, samples, 4, 1,
                                { .premultiplied = true, .half = half });
    };
  auto pixels = half ? read (std::uint16_t{}) : read (0.f);
  return ctx.finish_rgb (std::move (facts), std::move (pixels));
}
}
extern const decoder exr_decoder{ _matches, _read };
}
