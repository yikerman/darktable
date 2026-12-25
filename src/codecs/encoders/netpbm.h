/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/encoders/encoder.h"

#include <HalideBuffer.h>
#include <bit>

namespace dt
{
// these formats have no place to describe an arbitrary profile or alpha
inline void
validate_netpbm (const encoding_job &job, precision depth,
                 dt_colorspaces_color_profile_type_t type)
{
  const auto &o = job.output;
  if (job.depth != depth || job.delivery.settings.type != type || o.quality
      || o.compression || !o.metadata.empty () || o.mask_name
      || !o.discard_alpha)
    throw std::invalid_argument ("unsupported Netpbm output");
}

template <typename T>
void
write_netpbm (int fd, const encoded_image &image, auto kernel,
              std::stop_token stop)
{
  const auto &pixels = std::get<sample_buffer<T>> (image.pixels);
  const auto bounds = pixels.bounds ();
  const bool little = std::endian::native == std::endian::little;
  const bool pfm = std::is_same_v<T, float>;
  const auto header = std::string (pfm ? "PF\n" : "P6\n")
                      + std::to_string (bounds.width) + " "
                      + std::to_string (bounds.height)
                      + (pfm ? little ? "\n-1.0\n" : "\n1.0\n" : "\n65535\n");
  write_bytes (fd,
               { reinterpret_cast<const std::uint8_t *> (header.data ()),
                 header.size () },
               stop);
  auto rgb = Halide::Runtime::Buffer<T>::make_interleaved (bounds.width,
                                                           bounds.height, 3);
  if (kernel (pixels.raw (), little, rgb.raw_buffer ()))
    throw std::runtime_error ("Netpbm packing failed");
  write_bytes (fd, { rgb.raw_buffer ()->host, rgb.size_in_bytes () }, stop);
}
}
