/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/dng.h"

#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <jpeglib.h>
#include <stdexcept>

namespace dt
{
namespace
{
// limit libjpeg's nonlocal error exits to calls with no automatic C++ owners
struct jpeg_reader
{
  struct error_state
  {
    jpeg_error_mgr manager;
    std::jmp_buf failed;
  } error;
  jpeg_decompress_struct file{};
  JOCTET *profile = nullptr;
  unsigned int length = 0;

  ~jpeg_reader ()
  {
    std::free (profile);
    jpeg_destroy_decompress (&file);
  }

  void
  open (encoded_bytes bytes)
  {
    file.err = jpeg_std_error (&error.manager);
    error.manager.error_exit = [] (j_common_ptr state)
      {
        std::longjmp (reinterpret_cast<error_state *> (state->err)->failed, 1);
      };
    error.manager.emit_message = [] (j_common_ptr state, int level)
      {
        if (level < 0)
          state->err->error_exit (state);
      };
    if (setjmp (error.failed))
      throw std::invalid_argument ("invalid JPEG header");
    jpeg_create_decompress (&file);
    jpeg_mem_src (&file, bytes.data (), bytes.size ());
    jpeg_save_markers (&file, JPEG_APP0 + 1, 0xffff);
    jpeg_save_markers (&file, JPEG_APP0 + 2, 0xffff);
    jpeg_read_header (&file, true);
    jpeg_read_icc_profile (&file, &profile, &length);
  }

  void
  read (std::uint8_t *samples, int channels)
  {
    if (setjmp (error.failed))
      throw std::invalid_argument ("invalid JPEG image");
    file.out_color_space = channels == 4 ? JCS_CMYK : JCS_RGB;
    if (!jpeg_start_decompress (&file) || file.output_components != channels)
      throw std::invalid_argument ("invalid JPEG output layout");
    while (file.output_scanline < file.output_height)
      {
        JSAMPROW row
            = samples + file.output_scanline * file.output_width * channels;
        if (!jpeg_read_scanlines (&file, &row, 1))
          throw std::invalid_argument ("truncated JPEG scan");
      }
    if (!jpeg_finish_decompress (&file))
      throw std::invalid_argument ("incomplete JPEG");
  }
};

bool
_matches (encoded_bytes b)
{
  return b.size () >= 3 && !std::memcmp (b.data (), "\xff\xd8\xff", 3);
}

decoded_image
_read (const decode_context &ctx)
{
  jpeg_reader jpeg;
  jpeg.open (ctx.bytes ());
  const auto &file = jpeg.file;
  auto facts
      = ctx.facts (image_decoder::jpeg, file.image_width, file.image_height);
  for (auto *m = file.marker_list; m; m = m->next)
    if (m->marker == JPEG_APP0 + 1 && m->data_length >= 6
        && !std::memcmp (m->data, "Exif\0\0", 6))
      read_exif (facts, { m->data, m->data_length });

  const bool ink
      = file.jpeg_color_space == JCS_CMYK || file.jpeg_color_space == JCS_YCCK;
  const int channels = ink ? 4 : 3;
  const std::size_t n
      = std::size_t (file.image_width) * file.image_height * channels;
  ctx.admit_rgb (facts.full, n + 2 * std::size_t (jpeg.length));
  if (jpeg.profile)
    facts.embedded_profile.emplace (
        encoded_bytes{ jpeg.profile, jpeg.length });
  std::vector<std::uint8_t> samples (n);
  jpeg.read (samples.data (), channels);
  if (ink)
    return ctx.finish_cmyk (std::move (facts), samples.data (), 8,
                            file.saw_Adobe_marker);
  auto pixels = unpack_samples<std::uint8_t> (facts.full, samples, channels,
                                              1.f / 255);
  return ctx.finish_rgb (std::move (facts), std::move (pixels),
                         DT_COLORSPACE_SRGB);
}
}

dng_preview
decode_dng_preview (encoded_bytes bytes)
{
  jpeg_reader reader;
  reader.open (bytes);
  const auto &file = reader.file;
  if (file.jpeg_color_space != JCS_YCbCr)
    throw std::invalid_argument ("unsupported preview colors");
  const auto &y = file.comp_info[0], &cb = file.comp_info[1],
             &cr = file.comp_info[2];
  if (!cb.h_samp_factor || !cb.v_samp_factor
      || cb.h_samp_factor != cr.h_samp_factor
      || cb.v_samp_factor != cr.v_samp_factor
      || y.h_samp_factor % cb.h_samp_factor
      || y.v_samp_factor % cb.v_samp_factor)
    throw std::invalid_argument ("unsupported preview sampling");
  const int w = int (file.image_width), h = int (file.image_height);
  admit_rgb_samples ({ 0, 0, w, h });
  dng_preview result{ w,
                      h,
                      { y.h_samp_factor / cb.h_samp_factor,
                        y.v_samp_factor / cb.v_samp_factor },
                      std::vector<std::uint8_t> (std::size_t (w) * h * 3) };
  reader.read (result.rgb.data (), 3);
  return result;
}

extern const decoder jpeg_decoder{ _matches, _read };
}
