/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/encoders/stream.h"

#include <bit>
#include <format>
#include <png.h>

namespace dt
{
static void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const int level = o.compression.value_or (6);
  const auto depth = job.depth;
  if ((job.delivery.model != color_model::rgb
       && job.delivery.model != color_model::xyz)
      || (depth != precision::u8 && depth != precision::u16) || o.mask_name
      || job.packets.exif.size () > PNG_UINT_31_MAX
      || job.packets.xmp.size () > PNG_UINT_31_MAX
      || job.packets.iptc.size () > PNG_UINT_31_MAX / 3 || o.discard_alpha
      || o.quality || level < 0 || level > 9)
    throw std::invalid_argument ("unsupported PNG output");
}

// ImageMagick raw profile convention, 36 bytes per line
static std::string
_iptc (std::span<const std::uint8_t> bytes)
{
  if (bytes.empty ())
    return {};
  auto profile = std::format ("\niptc\n{:8}", bytes.size ());
  constexpr std::string_view hex = "0123456789abcdef";
  for (std::size_t i = 0; i < bytes.size (); ++i)
    {
      if (i % 36 == 0)
        profile += '\n';
      profile += hex[bytes[i] >> 4];
      profile += hex[bytes[i] & 15];
    }
  return profile + '\n';
}

struct png_writer
{
  png_struct *png = png_create_write_struct (PNG_LIBPNG_VER_STRING, nullptr,
                                             nullptr, nullptr);
  png_info *info = png ? png_create_info_struct (png) : nullptr;

  ~png_writer () { png_destroy_write_struct (&png, &info); }
};

template <typename T>
static void
_rows (int fd, const sample_buffer<T> &pixels, const encoded_image &image,
       const std::optional<light_levels> &levels, const encoding_job &job,
       std::stop_token stop)
{
  const auto &output = job.output;
  const auto &packets = job.packets;
  const auto iptc = _iptc (packets.iptc);
  const auto r = pixels.bounds ();
  const auto stream = encoder_stream (fd);
  static const std::map<std::string, const char *> keys{
    { "artist", "Author" },
    { "title", "Title" },
    { "description", "Description" },
    { "copyright", "Copyright" }
  };
  png_writer writer;
  auto *p = writer.png;
  auto *info = writer.info;
  if (!info)
    throw std::bad_alloc ();
  if (setjmp (png_jmpbuf (p)))
    throw std::runtime_error ("PNG encoding failed");

  png_init_io (p, stream.get ());
  png_set_IHDR (p, info, r.width, r.height, 8 * sizeof (T),
                PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
  png_set_compression_level (p, output.compression.value_or (6));
  if (const auto &t = image.cicp)
    png_set_cICP (p, info, t->primaries, t->transfer, t->matrix,
                  t->full_range);
  if (levels)
    png_set_cLLI (p, info, levels->peak, levels->average);
  if (image.icc)
    {
      const auto bytes = image.icc->bytes ();
      png_set_iCCP (p, info, "ICC", PNG_COMPRESSION_TYPE_BASE, bytes.data (),
                    bytes.size ());
    }
  const auto text = [&] (const char *key, const std::string &value, int type)
    {
      png_text field{};
      field.compression = type;
      field.key = const_cast<char *> (key);
      field.text = const_cast<char *> (value.c_str ());
      png_set_text (p, info, &field, 1);
    };
  for (const auto &[key, value] : output.metadata)
    text (keys.at (key), value, PNG_ITXT_COMPRESSION_NONE);
  if (output.selected_metadata && !packets.xmp.empty ())
    text ("XML:com.adobe.xmp", packets.xmp, PNG_ITXT_COMPRESSION_NONE);
  if (!iptc.empty ())
    text ("Raw profile type iptc", iptc, PNG_TEXT_COMPRESSION_zTXt);
  if (!packets.exif.empty ())
    png_set_eXIf_1 (p, info, packets.exif.size (),
                    const_cast<png_bytep> (packets.exif.data ()));
  png_write_info (p, info);
  if constexpr (sizeof (T) == 2 && std::endian::native == std::endian::little)
    png_set_swap (p);
  for (int y = 0; y < r.height; ++y)
    {
      check_canceled (stop);
      png_write_row (p, pixels.raw ()->host
                            + std::size_t (y) * pixels.row_stride ()
                                  * sizeof (T));
    }
  png_write_end (p, info);
  if (fflush (stream.get ()))
    throw std::system_error (errno, std::generic_category ());
}

static void
_write (int fd, const encoded_image &image, const image_buffer *,
        const encoding_job &job, std::stop_token stop)
{
  std::optional<light_levels> levels;
  if (image.cicp && image.cicp->transfer == 16)
    levels = pq_light (image);
  if (auto *p = std::get_if<sample_buffer<std::uint8_t>> (&image.pixels))
    _rows (fd, *p, image, levels, job, stop);
  else
    _rows (fd, std::get<sample_buffer<std::uint16_t>> (image.pixels), image,
           levels, job, stop);
}

extern const encoder png_encoder{
  _validate, _write, { .xmp = true, .exif = true, .iptc = true }
};
}
