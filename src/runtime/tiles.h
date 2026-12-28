/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/lifetime.h"
#include "runtime/photo.h"

namespace dt
{
struct tile_stats
{
  std::size_t tiles = 0, max_input_pixels = 0;
  bool whole_frame = false;
  std::size_t device_tiles = 0, submitted = 0, uploaded = 0, downloaded = 0;
  int retry_code = 0;
};

struct tile_options
{
  int width = 512, height = 512;
  bool serial = false;
  tile_stats *stats = nullptr;
  backend device = backend::cpu;
  const guide_lookup *guides = nullptr;
};

// one attempt within memory_budget::evaluate. any guide copies must use
// that attempt's working pool and be released before a retry
evaluated_image render_tiles (const request_ptr &request,
                              const decoded_image &original,
                              const memory_budget &work, tile_options options,
                              std::stop_token stop);

// the caller owns the decoded original. all jobs sharing the pool compete
// for its capacity, including pending scratch and retained result buffers.
typed_settings
analyze_tiled (request_ptr request, const decoded_image &original,
               const input_analysis &reduce, const memory_budget &budget,
               tile_options options = {}, std::stop_token stop = {});
evaluated_image evaluate_tiled (request_ptr request,
                                const decoded_image &original,
                                const memory_budget &budget,
                                tile_options options = {},
                                std::stop_token stop = {});
}
