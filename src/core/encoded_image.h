/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/source.h"

#include <stdexcept>

namespace dt
{
enum class precision
{
  u8,
  u10,
  u12,
  u16,
  f16,
  f32
};

constexpr bool
floating_point (precision depth)
{
  return depth == precision::f16 || depth == precision::f32;
}

constexpr int
sample_bits (precision depth)
{
  switch (depth)
    {
    case precision::u8:
      return 8;
    case precision::u10:
      return 10;
    case precision::u12:
      return 12;
    case precision::u16:
    case precision::f16:
      return 16;
    case precision::f32:
      return 32;
    }
  throw std::invalid_argument ("unknown sample precision");
}

// ITU-T H.273, RGB matrix coefficients and full range before a codec's YUV
// conversion
struct cicp_tags
{
  int primaries, transfer, matrix = 0, full_range = 1;
  bool operator== (const cicp_tags &) const = default;
};

using coded_pixels = std::variant<image_buffer, sample_buffer<std::uint8_t>,
                                  sample_buffer<std::uint16_t>>;

struct encoded_image
{
  coded_pixels pixels;
  std::optional<pinned_asset> icc;
  std::optional<cicp_tags> cicp;
  // integer codes are right-aligned. float encoders consume unclamped float32.
  precision depth;
  dt_iop_color_intent_t intent;
  bool linear_rgb = false;
};
}
