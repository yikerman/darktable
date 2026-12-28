/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/export_output.h"
#include "core/bound_target.h"
#include "core/encoded_image.h"
#include "core/work_queue.h"

#include <functional>
#include <span>
#include <string>

namespace dt
{
struct encoder;

struct mask_layer
{
  std::string name;
  image_buffer pixels;
};

// what one file is asked to hold, known before any pixel is
struct encoding_job
{
  const export_output &output;
  const bound_target &delivery;
  pixel_rect region;
  precision depth;
  const encoder &codec;
  metadata_packets packets{};
  std::function<void (std::size_t)> admit_layers{};

  void write (int fd, const encoded_image &image,
              std::span<const mask_layer> masks, std::stop_token stop) const;
};

// a writer borrows the private file descriptor. only the caller publishes it.
struct encoder
{
  void (*validate) (const encoding_job &);
  void (*encode) (int, const encoded_image &, std::span<const mask_layer>,
                  const encoding_job &, std::stop_token);
  metadata_support metadata{};
  bool (*available) () = nullptr;
  std::size_t mask_name_limit = 0;

  encoding_job prepare (const export_output &output,
                        const bound_target &delivery, pixel_rect region,
                        precision depth) const;
};

const encoder *find_encoder (export_format format);

coded_pixels pack_layer (const image_buffer &source, precision depth,
                         sample_format format);

struct light_levels
{
  float peak, average;
};
light_levels pq_light (const encoded_image &image);
// AV1 and HEVC use the same full-range YUV policy
jpeg_sampling yuv_sampling (const export_output &output);
cicp_tags yuv_tags (const encoded_image &image, bool lossless);
void validate_yuv (const encoding_job &job);

void write_bytes (int fd, std::span<const std::uint8_t> bytes,
                  std::stop_token stop);
}
