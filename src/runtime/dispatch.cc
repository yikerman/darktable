/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/dispatch.h"

namespace dt
{
render_dispatch::render_dispatch (execution_options options)
    : options (options), work (options.work_bytes),
      storage (options.cache_bytes), cache (storage)
{
  if (!backend_built (options.device) || options.edge <= 0)
    throw std::invalid_argument ("unavailable render configuration");
}

typed_settings
render_dispatch::analyze (request_ptr request, const decoded_image &original,
                          const input_analysis &reduce, std::stop_token stop,
                          tile_stats *stats) const
{
  return analyze_tiled (
      std::move (request), original, reduce, work,
      { options.edge, options.edge, false, stats, options.device }, stop);
}

evaluated_image
render_dispatch::render (request_ptr request, const decoded_image &original,
                         std::stop_token stop, render_stats *stats)
{
  check_canceled (stop);
  const auto key = make_cache_key (*request, original, cache_stage::working,
                                   options.device);
  if (options.cache_bytes)
    if (auto hit = cache.reuse (key, *request))
      {
        check_canceled (stop);
        if (stats)
          *stats = { {}, true };
        return std::move (*hit);
      }

  const auto attempt = [&] (const memory_budget &local)
    {
      render_cache::guides guides{ cache, key, local, stop };
      const guide_lookup lookup = std::ref (guides);
      tile_stats tiles;
      const tile_options policy{
        options.edge,
        options.edge,
        false,
        &tiles,
        options.device,
        request->options.purpose == render_purpose::preview ? &lookup : nullptr
      };
      auto result = render_tiles (request, original, local, policy, stop);
      check_canceled (stop);
      // a failed device result must never populate the device cache with
      // replay pixels
      if (options.cache_bytes && !tiles.retry_code)
        {
          guides.publish ();
          if (guides.cacheable)
            cache.publish (key, result, stop);
        }
      if (stats)
        *stats = { tiles, false };
      return result;
    };
  return work.evaluate (attempt, stop);
}
}
