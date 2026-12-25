/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/work_queue.h"

namespace dt
{
// copies refer to one pool. reserve before admission so a worker never
// waits for memory held by another job that needs the same worker.
class memory_budget
{
  struct pool;
  std::shared_ptr<pool> state;

public:
  class reservation
  {
    friend class memory_budget;
    std::shared_ptr<pool> state;
    std::size_t bytes;
    reservation (std::shared_ptr<pool> owner, std::size_t count);

  public:
    reservation (const reservation &) = delete;
    ~reservation ();
  };
  using claim = std::shared_ptr<const reservation>;

  explicit memory_budget (std::size_t capacity);
  std::size_t capacity () const;
  std::size_t used () const;
  std::size_t peak () const;
  [[nodiscard]] claim reserve (std::size_t bytes,
                               std::stop_token stop = {}) const;

  // the last crop or asynchronous reader releases the underlying allocation
  template <typename T = float>
  sample_buffer<T> allocate (pixel_rect bounds, sample_format format,
                             sample_grid grid = {},
                             std::stop_token stop = {}) const;
};
}
