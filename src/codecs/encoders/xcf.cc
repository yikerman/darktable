/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/output_tags.h"

extern "C"
{
#include <xcf.h>
}
#include <fcntl.h>
#include <sys/mman.h>
#include <system_error>
#include <unistd.h>
#include <zlib.h>

namespace dt
{
namespace
{
void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const auto depth = job.depth;
  const int compression = o.compression.value_or (XCF_PROP_COMPRESSION_ZLIB);
  if (job.delivery.model != color_model::rgb
      || (depth != precision::u8 && depth != precision::u16
          && !floating_point (depth))
      || o.quality || o.discard_alpha
      || (compression != XCF_PROP_COMPRESSION_NONE
          && compression != XCF_PROP_COMPRESSION_ZLIB))
    throw std::invalid_argument ("unsupported XCF output");
}

xcf_precision_t
_precision (const encoded_image &image)
{
  const bool linear = image.linear_rgb;
  switch (image.depth)
    {
    case precision::u8:
      return linear ? XCF_PRECISION_I_8_L : XCF_PRECISION_I_8_G;
    case precision::u16:
      return linear ? XCF_PRECISION_I_16_L : XCF_PRECISION_I_16_G;
    case precision::f16:
      return linear ? XCF_PRECISION_F_16_L : XCF_PRECISION_F_16_G;
    case precision::f32:
      return linear ? XCF_PRECISION_F_32_L : XCF_PRECISION_F_32_G;
    default:
      throw std::invalid_argument ("unsupported XCF precision");
    }
}

void
_check (int ok)
{
  if (!ok)
    throw std::runtime_error ("cannot write XCF");
}

// libxcf accepts only a path and ignores fclose errors (libxcf/xcf.c:791-850).
// reserve space for all tiles in a private memory file. disk writes use the
// same checked, cancellable descriptor path as the other encoders.
struct xcf_stream
{
  const int fd = memfd_create ("darktable-xcf", MFD_CLOEXEC);
  ~xcf_stream ()
  {
    if (fd >= 0)
      close (fd);
  }

  void
  copy (int destination, std::stop_token stop) const
  {
    std::array<std::uint8_t, 65536> chunk;
    for (;;)
      {
        const auto n = read (fd, chunk.data (), chunk.size ());
        if (n < 0 && errno == EINTR)
          continue;
        if (n < 0)
          throw std::system_error (errno, std::generic_category ());
        if (n == 0)
          return;
        write_bytes (destination, { chunk.data (), std::size_t (n) }, stop);
      }
  }
};

void
_write (int fd, const encoded_image &image, std::span<const mask_layer> masks,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  const auto r
      = std::visit ([] (const auto &p) { return p.bounds (); }, image.pixels);
  const auto icc = embedded_icc (image);
  const auto profile = icc.bytes ();
  const auto exif = job.packets.exif_app1 ();
  const auto xmp = job.packets.xmp.empty () ? std::string{}
                                            : "GIMP_XMP_1" + job.packets.xmp;
  const auto tiles = ((r.width + 63u) / 64) * ((r.height + 63u) / 64);
  const std::size_t data = std::size_t (r.width) * r.height
                           * (4 + masks.size ())
                           * (sample_bits (image.depth) / 8);
  // XCF v12 stores 64-bit tile pointers but libxcf keeps list offsets in 32
  // bits
  auto size
      = data + 4096 + profile.size () + xmp.size () + exif.size ()
        + tiles * (1 + masks.size ()) * (compressBound (65536) - 65536 + 8);
  // channel header, hierarchy and list entries (libxcf/xcf.c:523-578,635-655)
  for (const auto &mask : masks)
    size += 256 + mask.name.size ();
  if (size > UINT32_MAX)
    throw std::length_error ("XCF exceeds writer limit");

  if (!masks.empty () && job.admit_layers)
    {
      // the file and one packed plane are live together
      const auto packed
          = std::size_t (r.width) * r.height * (sample_bits (image.depth) / 8);
      job.admit_layers (size + packed);
    }
  xcf_stream stream;
  if (stream.fd < 0)
    throw std::system_error (errno, std::generic_category ());
  const auto path = "/proc/self/fd/" + std::to_string (stream.fd);
  std::unique_ptr<XCF, decltype (&xcf_close)> file (xcf_open (path.c_str ()),
                                                    xcf_close);
  if (!file)
    throw std::runtime_error ("cannot open XCF stream");
  if (fallocate (stream.fd, FALLOC_FL_KEEP_SIZE, 0, size))
    throw std::system_error (errno, std::generic_category ());

  auto *xcf = file.get ();
  const auto set = [xcf] (xcf_field_t field, auto... args)
    { _check (xcf_set (xcf, field, args...)); };
  set (XCF_BASE_TYPE, XCF_BASE_TYPE_RGB);
  set (XCF_WIDTH, std::uint32_t (r.width));
  set (XCF_HEIGHT, std::uint32_t (r.height));
  set (XCF_PRECISION, _precision (image));
  set (XCF_N_LAYERS, 1u);
  set (XCF_N_CHANNELS, std::uint32_t (masks.size ()));
  set (XCF_OMIT_BASE_ALPHA, 0u);
  set (XCF_PROP, XCF_PROP_COMPRESSION,
       output.compression.value_or (XCF_PROP_COMPRESSION_ZLIB));
  set (XCF_PROP, XCF_PROP_PARASITES, "icc-profile", XCF_PARASITE_PERSISTENT,
       std::uint32_t (profile.size ()), profile.data ());
  const auto parasite = [&] (const char *key, const std::string &value)
    {
      if (!value.empty ())
        set (XCF_PROP, XCF_PROP_PARASITES, key, XCF_PARASITE_PERSISTENT,
             std::uint32_t (value.size ()),
             reinterpret_cast<const std::uint8_t *> (value.data ()));
    };
  parasite ("exif-data", exif);
  parasite ("gimp-metadata", xmp);

  _check (xcf_add_layer (xcf));
  set (XCF_WIDTH, std::uint32_t (r.width));
  set (XCF_HEIGHT, std::uint32_t (r.height));
  set (XCF_NAME, "image");
  const auto add = [&] (const auto &pixels)
    { _check (xcf_add_data (xcf, pixels.raw ()->host, pixels.channels ())); };
  const auto pack = [&] (const image_buffer &pixels)
    { std::visit (add, pack_layer (pixels, image.depth, pixels.format ())); };
  if (floating_point (image.depth))
    pack (std::get<image_buffer> (image.pixels));
  else
    std::visit (add, image.pixels);

  for (const auto &mask : masks)
    {
      check_canceled (stop);
      _check (xcf_add_channel (xcf));
      set (XCF_NAME, mask.name.c_str ());
      set (XCF_PROP, XCF_PROP_VISIBLE, 0u);
      pack (mask.pixels);
    }
  _check (xcf_close (file.release ()));
  stream.copy (fd, stop);
}
}

extern const encoder xcf_encoder{ .validate = _validate,
                                  .encode = _write,
                                  .metadata = { .xmp = true, .exif = true },
                                  .mask_name_limit = UINT32_MAX - 1 };
}
