/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/cache.h"
#include "runtime/tiles.h"

namespace dt
{
struct execution_options
{
  backend device = backend::cpu;
  int edge = 512;
  std::size_t work_bytes = 2ull << 30;
  std::size_t cache_bytes = 256ull << 20;
};

struct render_stats
{
  tile_stats tiles;
  bool reused = false;
};

// one dispatcher per workspace. retained cache entries cannot exhaust the
// working pool needed to complete a miss. caller owns the decoded original.
class render_dispatch
{
public:
  explicit render_dispatch (execution_options options = {});
  evaluated_image render (request_ptr request, const decoded_image &original,
                          std::stop_token stop = {},
                          render_stats *stats = nullptr);
  // complete input of options.through, on the requested grid
  typed_settings analyze (request_ptr request, const decoded_image &original,
                          const input_analysis &reduce,
                          std::stop_token stop = {},
                          tile_stats *stats = nullptr) const;
  [[nodiscard]] memory_budget::claim
  reserve (std::size_t bytes, std::stop_token stop) const
  {
    return work.reserve (bytes, stop);
  }
  void
  clear ()
  {
    cache.clear ();
  }
  std::size_t
  peak () const
  {
    return work.peak () + storage.peak ();
  }
  std::size_t
  used () const
  {
    return work.used () + storage.used ();
  }

private:
  const execution_options options;
  memory_budget work, storage;
  render_cache cache;
};
}
