/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/device.h"
#include "runtime/photo.h"

#include <list>
#include <mutex>

namespace dt
{
enum class cache_stage
{
  working,
  display,
  encoded
};

// exact value identity at the requested prefix. no reference to the original,
// catalog, view generation or observation results survives in a key.
class cache_key
{
  struct inputs;
  std::shared_ptr<const inputs> data;
  explicit cache_key (std::shared_ptr<const inputs> data)
      : data (std::move (data))
  {
  }
  friend class render_cache;
  cache_key guide (instance_id id, const operation_values &settings,
                   pixel_rect window) const;
  friend cache_key make_cache_key (const render_request &,
                                   const decoded_image &, cache_stage, backend,
                                   std::uint64_t);

public:
  bool operator== (const cache_key &other) const;
};

cache_key make_cache_key (const render_request &request,
                          const decoded_image &original,
                          cache_stage stage = cache_stage::working,
                          backend target = backend::cpu,
                          std::uint64_t algorithm = 1);

class render_cache
{
public:
  using pin = std::shared_ptr<const evaluated_image>;

  explicit render_cache (memory_budget budget, std::size_t max_entries = 64);
  // publish takes a private snapshot of completed host pixels. a full pool
  // with no evictable entry skips retention without failing a render.
  bool publish (const cache_key &key, const evaluated_image &result,
                std::stop_token stop = {});
  pin find (const cache_key &key);
  // borrowed samples and their crops are read-only. observations are always
  // requested afresh. an unavailable measurement stage needs a cold run.
  std::optional<evaluated_image> reuse (const cache_key &key,
                                        const render_request &request);
  void clear ();

private:
  struct entry
  {
    cache_key key;
    pin image;
  };
  pin lookup (const cache_key &key);
  bool trim (std::size_t bytes);
  bool insert (entry saved, std::stop_token stop);

  memory_budget budget;
  std::size_t limit;
  std::mutex mutex;
  std::list<entry> recent;

public:
  // per render. a canceled or replayed attempt never publishes its planes
  struct guides
  {
    render_cache &cache;
    const cache_key &frame;
    const memory_budget &work;
    std::stop_token stop;
    std::vector<entry> pending{};
    std::map<instance_id, std::shared_ptr<const image_buffer>> complete{};
    bool cacheable = true;

    operation_guide operator() (device_chain &, const operation_context &,
                                const operation_values &, bool retain,
                                const std::function<image_buffer ()> &compute);
    void publish ();
  };
};
}
