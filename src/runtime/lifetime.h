/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/work_queue.h"

#include <memory>
#include <new>
#include <utility>

namespace dt
{
// copies refer to one pool. reserve before admission so a worker never
// waits for memory held by another job that needs the same worker.
class memory_budget
{
  struct pool;
  std::shared_ptr<pool> state;
  std::shared_ptr<std::size_t> account;

  struct contention final : std::bad_alloc
  {
  };

  struct evaluation
  {
    const memory_budget &budget;
    evaluation (memory_budget &budget, std::stop_token stop);
    evaluation (const evaluation &) = delete;
    ~evaluation ();
    void replay (std::stop_token stop);
  };

public:
  class reservation
  {
    friend class memory_budget;
    std::shared_ptr<pool> state;
    std::shared_ptr<std::size_t> account;
    std::size_t bytes;
    reservation (const memory_budget &budget, std::size_t count);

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

  // run must finish independently, use the supplied pool and unwind its
  // claims on failure. it may return images that keep their claims.
  // only a refusal caused by other active work permits one exclusive replay
  template <typename F>
  auto
  evaluate (const F &run, std::stop_token stop = {}) const
  {
    auto local = *this;
    evaluation turn (local, stop);
    try
      {
        return run (std::as_const (local));
      }
    catch (const contention &)
      {
        turn.replay (stop);
      }
    return run (std::as_const (local));
  }

  // the last crop or asynchronous reader releases the underlying allocation
  template <typename T = float>
  sample_buffer<T> allocate (pixel_rect bounds, sample_format format,
                             sample_grid grid = {},
                             std::stop_token stop = {}) const;
};
}
