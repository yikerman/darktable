/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "dt_hl_layer_f16_cpu.h"
#include "dt_hl_layer_f32_cpu.h"

#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfIO.h>
#include <OpenEXR/ImfOpaqueAttribute.h>
#include <OpenEXR/ImfOutputFile.h>
#include <OpenEXR/ImfStandardAttributes.h>
#include <OpenEXR/ImfStringAttribute.h>
#include <lcms2.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <system_error>
#include <vector>

namespace dt
{
namespace
{
void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const int compression = o.compression.value_or (Imf::PIZ_COMPRESSION);
  if (!job.delivery.linear_rgb || !floating_point (job.depth)
      || job.packets.exif.size () > INT_MAX - 4
      || job.packets.xmp.size () > INT_MAX || o.discard_alpha || o.quality
      || compression < 0 || compression >= Imf::NUM_COMPRESSION_METHODS)
    throw std::invalid_argument ("unsupported EXR output");
}

class exr_stream : public Imf::OStream
{
  int fd;

  std::uint64_t
  seek (off_t position, int origin)
  {
    const auto offset = lseek (fd, position, origin);
    if (offset < 0)
      {
        failed = true;
        throw std::system_error (errno, std::generic_category ());
      }
    return offset;
  }

public:
  // OpenEXR updates chunk offsets from the OutputFile destructor
  bool failed = false;
  explicit exr_stream (int fd) : Imf::OStream ("darktable"), fd (fd) {}
  std::uint64_t
  tellp () override
  {
    return seek (0, SEEK_CUR);
  }
  void
  seekp (std::uint64_t position) override
  {
    seek (position, SEEK_SET);
  }
  void
  write (const char *data, int n) override
  {
    try
      {
        write_bytes (
            fd,
            { reinterpret_cast<const std::uint8_t *> (data), std::size_t (n) },
            {});
      }
    catch (...)
      {
        failed = true;
        throw;
      }
  }
};

Imf::Chromaticities
_primaries (const encoded_image &image)
{
  const Imath::V2f d65{ .31271f, .32902f };
  if (image.cicp)
    {
      if (image.cicp->primaries == 9)
        return { { .708f, .292f }, { .17f, .797f }, { .131f, .046f }, d65 };
      return { { .64f, .33f }, { .30f, .60f }, { .15f, .06f }, d65 };
    }

  // ICC matrix colorants are already adapted to the D50 connection space
  const auto bytes = image.icc->bytes ();
  std::unique_ptr<void, decltype (&cmsCloseProfile)> profile (
      cmsOpenProfileFromMem (bytes.data (), bytes.size ()), cmsCloseProfile);
  if (!profile)
    throw std::invalid_argument ("invalid output profile");
  auto xy = [&] (cmsTagSignature tag)
    {
      const auto *primary
          = static_cast<const cmsCIEXYZ *> (cmsReadTag (profile.get (), tag));
      if (!primary)
        throw std::invalid_argument ("missing matrix colorant");
      cmsCIExyY color;
      cmsXYZ2xyY (&color, primary);
      return Imath::V2f (color.x, color.y);
    };
  return { xy (cmsSigRedColorantTag),
           xy (cmsSigGreenColorantTag),
           xy (cmsSigBlueColorantTag),
           { float (cmsD50_xyY ()->x), float (cmsD50_xyY ()->y) } };
}

template <typename T>
void
_encode (int fd, const encoded_image &image, std::span<const mask_layer> masks,
         const encoding_job &job, std::stop_token stop, auto kernel)
{
  const auto &output = job.output;
  const auto &source = std::get<image_buffer> (image.pixels);
  const auto r = source.bounds ();
  auto pixels
      = sample_buffer<T>::allocate (r, source.format (), source.grid ());
  if (kernel (source.raw (), 1, pixels.raw ()))
    throw std::runtime_error ("EXR alpha association failed");

  Imf::Header header (r.width, r.height);
  header.compression ()
      = Imf::Compression (output.compression.value_or (Imf::PIZ_COMPRESSION));
  Imf::addChromaticities (header, _primaries (image));
  Imf::addWhiteLuminance (header, DT_HDR_REFERENCE_WHITE_NITS);
  const auto &exif = job.packets.exif;
  if (!exif.empty ())
    {
      // darktable's blob stores a little-endian byte count before the TIFF
      // data
      std::vector<std::uint8_t> blob;
      for (int shift : { 0, 8, 16, 24 })
        blob.push_back (std::uint8_t (exif.size () >> shift));
      blob.append_range (exif);
      header.insert (
          "exif", Imf::OpaqueAttribute ("blob", blob.size (), blob.data ()));
    }
  if (!job.packets.xmp.empty ())
    header.insert ("xmp", Imf::StringAttribute (job.packets.xmp));

  Imf::FrameBuffer frame;
  constexpr auto type = std::is_same_v<T, float> ? Imf::FLOAT : Imf::HALF;
  for (int c = 0; c < 4; ++c)
    {
      const char name[]{ "RGBA"[c], 0 };
      header.channels ().insert (name, Imf::Channel (type, 1, 1, true));
      frame.insert (name,
                    Imf::Slice (type,
                                reinterpret_cast<char *> (pixels.raw ()->host)
                                    + c * sizeof (T),
                                4 * sizeof (T),
                                pixels.row_stride () * sizeof (T)));
    }
  std::vector<coded_pixels> layers;
  const bool half = type == Imf::HALF && !output.mask_name;
  if (half && job.admit_layers)
    job.admit_layers (std::size_t (r.width) * r.height * masks.size ()
                      * sizeof (std::uint16_t));
  const auto channel = half ? Imf::HALF : Imf::FLOAT;
  const auto stride = half ? sizeof (std::uint16_t) : sizeof (float);
  for (const auto &mask : masks)
    {
      check_canceled (stop);
      const auto name = mask.name + ".Y";
      header.channels ().insert (name, Imf::Channel (channel, 1, 1, true));
      auto *data = mask.pixels.raw ();
      if (half)
        {
          auto &packed = layers.emplace_back (
              pack_layer (mask.pixels, image.depth, mask.pixels.format ()));
          data = std::get<sample_buffer<std::uint16_t>> (packed).raw ();
        }
      frame.insert (name,
                    Imf::Slice (channel, reinterpret_cast<char *> (data->host),
                                stride, data->dim[1].stride * stride));
    }

  exr_stream stream (fd);
  {
    Imf::OutputFile file (stream, header, 1);
    file.setFrameBuffer (frame);
    for (int y = 0; y < r.height; y += 64)
      {
        check_canceled (stop);
        file.writePixels (std::min (64, r.height - y));
      }
  }
  if (stream.failed)
    throw std::runtime_error ("cannot finish EXR");
}

void
_write (int fd, const encoded_image &image, std::span<const mask_layer> masks,
        const encoding_job &job, std::stop_token stop)
{
  if (image.depth == precision::f16)
    _encode<std::uint16_t> (fd, image, masks, job, stop, dt_hl_layer_f16_cpu);
  else
    _encode<float> (fd, image, masks, job, stop, dt_hl_layer_f32_cpu);
}
}

extern const encoder exr_encoder{ .validate = _validate,
                                  .encode = _write,
                                  .metadata = { .xmp = true, .exif = true },
                                  .mask_name_limit
                                  = Imf::Name::MAX_LENGTH - 2 };
}
