/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/input.h"

namespace dt
{
using encoded_bytes = std::span<const std::uint8_t>;

void admit_rgb_samples (pixel_rect full, std::size_t extra_bytes = 0,
                        const decode_admission &admit = {});
image_buffer orient_samples (image_buffer pixels, int orientation);

// mask samples use the file's channel codes, without color or EXIF transforms
image_buffer png_channels (encoded_bytes bytes);
image_buffer pfm_channels (encoded_bytes bytes);

struct decode_context
{
  const pinned_source &source;
  decode_quality quality;
  const decode_color &color;
  const decode_admission &admit;

  encoded_bytes
  bytes () const
  {
    return source.bytes ();
  }
  input_facts facts (image_decoder decoder, int width, int height) const;

  // before allocating samples, reserve two float RGBA images plus any other
  // simultaneously live storage, including the retained profile
  void
  admit_rgb (pixel_rect full, std::size_t extra_bytes = 0) const
  {
    admit_rgb_samples (full, extra_bytes, admit);
  }

  decoded_image finish_cmyk (input_facts facts, const void *interleaved,
                             int bits, bool inverted) const;

  // input is straight RGBA in the assigned or embedded profile or the
  // fallback, still in file orientation. output is always oriented linear
  // working RGB.
  decoded_image finish_rgb (input_facts facts, image_buffer pixels,
                            dt_colorspaces_color_profile_type_t fallback
                            = DT_COLORSPACE_LIN_REC709) const;
};

enum class lab_encoding
{
  none,
  cie,
  icc
};
struct unpack_options
{
  bool premultiplied = false;
  bool invert_gray = false;
  bool planar = false;
  bool half = false;
  lab_encoding lab = lab_encoding::none;
  int row_stride = 0;
  bool padding = false;
};

// gray, gray-alpha, RGB or RGBA in native byte order, zero origin
template <typename T>
image_buffer unpack_samples (pixel_rect full, std::span<const T> samples,
                             int channels, float scale,
                             unpack_options options = {});

void read_exif (input_facts &facts, encoded_bytes bytes);
dt_colorspaces_color_profile_type_t input_cicp (int primaries, int transfer);
pinned_asset input_profile (const std::array<double, 8> &xy, double exponent);

struct decoder
{
  bool (*matches) (encoded_bytes);
  decoded_image (*read) (const decode_context &);
};

const decoder &select_decoder (encoded_bytes bytes);
}
