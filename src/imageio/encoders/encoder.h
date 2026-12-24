/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "control/jobs/pinned_export.h"
#include "develop/render/delivery.h"

namespace dt
{
// a writer borrows the private file descriptor. only the caller publishes it.
struct encoder
{
  void (*validate)(const pinned_export &);
  void (*write)(int, const encoded_image &, const image_buffer *, const export_output &, std::stop_token);
  bool (*available)() = nullptr;
};

const encoder *find_encoder(export_format format);

struct light_levels { float peak, average; };
light_levels pq_light(const encoded_image &image);
// AV1 and HEVC use the same full-range YUV policy
jpeg_sampling yuv_sampling(const export_output &output);
cicp_tags yuv_tags(const encoded_image &image, bool lossless);
void validate_yuv(const pinned_export &job);

std::string xmp_packet(const export_output &output);
void write_bytes(int fd, std::span<const std::uint8_t> bytes, std::stop_token stop);
}
