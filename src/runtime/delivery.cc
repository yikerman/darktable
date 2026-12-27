/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/delivery.h"
#include "codecs/output_tags.h"
#include "dt_hl_pack_u16_cpu.h"
#include "dt_hl_pack_u8_cpu.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
template <typename T>
static sample_buffer<T>
_pack (const image_buffer &image, const render_options &options, auto kernel)
{
  auto packed = sample_buffer<T>::allocate (image.bounds (), image.format (),
                                            image.grid ());
  const bool ink = image.format ().role == channel_role::ink;
  const int maximum = (1 << sample_bits (options.depth)) - 1;
  if (kernel (image.raw (), options.dithering == dither::automatic, ink,
              maximum, packed.raw ()))
    throw std::runtime_error ("quantization failed");
  return packed;
}

encoded_image
deliver_pixels (const render_request &request, const evaluated_image &image,
                xyz_encoding xyz)
{
  const auto &options = request.options;
  if (options.display || request.delivery.model != options.format.model)
    throw std::invalid_argument ("delivery and requested encoding disagree");
  if (options.format.role == channel_role::ink
      && options.depth != precision::u8 && options.depth != precision::u16)
    throw std::invalid_argument ("ink output requires 8 or 16 bits");

  const auto channels = delivery_channels (request, image, xyz);
  if (channels.format () != options.format)
    throw std::invalid_argument ("unexpected delivery channels");
  const bool tristimulus = request.delivery.model == color_model::xyz;
  const auto icc = tristimulus && xyz == xyz_encoding::cicp_e
                       ? std::nullopt
                       : output_icc (request.delivery);
  const auto cicp = tristimulus && xyz == xyz_encoding::icc_d50
                        ? std::nullopt
                        : output_cicp (request.delivery);
  coded_pixels pixels = channels;
  if (options.depth == precision::u8)
    pixels = _pack<std::uint8_t> (channels, options, dt_hl_pack_u8_cpu);
  else if (!floating_point (options.depth))
    pixels = _pack<std::uint16_t> (channels, options, dt_hl_pack_u16_cpu);
  return { std::move (pixels),
           icc,
           cicp,
           options.depth,
           request.delivery.settings.intent,
           request.delivery.linear_rgb };
}
}
