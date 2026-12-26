/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/lifetime.h"

#include <algorithm>
#include <climits>
#include <condition_variable>
#include <mutex>
#include <new>
#include <vector>

namespace dt
{
struct memory_budget::pool
{
  explicit pool (std::size_t capacity) : capacity (capacity) {}
  const std::size_t capacity;
  std::mutex mutex;
  std::size_t used = 0, peak = 0;
  std::condition_variable_any ready;
  std::vector<const std::size_t *> active, waiting;
};

memory_budget::evaluation::evaluation (memory_budget &budget,
                                       std::stop_token stop)
    : budget (budget)
{
  budget.account = std::make_shared<std::size_t> ();
  auto &pool = *budget.state;
  std::unique_lock lock (pool.mutex);
  pool.ready.wait (lock, stop, [&] { return pool.waiting.empty (); });
  check_canceled (stop);
  pool.active.push_back (budget.account.get ());
}

void
memory_budget::evaluation::replay (std::stop_token stop)
{
  auto &pool = *budget.state;
  std::unique_lock lock (pool.mutex);
  pool.waiting.push_back (budget.account.get ());
  std::erase (pool.active, budget.account.get ());
  pool.ready.notify_all ();
  pool.ready.wait (lock, stop,
                   [&]
                     {
                       return pool.active.empty ()
                              && pool.waiting.front ()
                                     == budget.account.get ();
                     });
  check_canceled (stop);
}

memory_budget::evaluation::~evaluation ()
{
  auto &pool = *budget.state;
  std::lock_guard lock (pool.mutex);
  std::erase (pool.active, budget.account.get ());
  std::erase (pool.waiting, budget.account.get ());
  pool.ready.notify_all ();
}

memory_budget::memory_budget (std::size_t capacity)
    : state (std::make_shared<pool> (capacity))
{
}

std::size_t
memory_budget::capacity () const
{
  return state->capacity;
}

std::size_t
memory_budget::used () const
{
  std::lock_guard lock (state->mutex);
  return state->used;
}

std::size_t
memory_budget::peak () const
{
  std::lock_guard lock (state->mutex);
  return state->peak;
}

memory_budget::reservation::reservation (const memory_budget &budget,
                                         std::size_t count)
    : state (budget.state), account (budget.account), bytes (count)
{
  std::lock_guard lock (state->mutex);
  auto available = state->capacity - state->used;
  if (bytes > available)
    {
      // a returned image can outlive the worker. only concurrent evaluations
      // can free space without requiring a waiting worker to run
      if (account)
        for (const auto *other : state->active)
          if (other != account.get ())
            available += *other;
      if (bytes <= available)
        throw contention ();
      throw std::bad_alloc ();
    }
  if (account)
    *account += bytes;
  state->used += bytes;
  state->peak = std::max (state->peak, state->used);
}

memory_budget::reservation::~reservation ()
{
  std::lock_guard lock (state->mutex);
  if (account)
    *account -= bytes;
  state->used -= bytes;
}

memory_budget::claim
memory_budget::reserve (std::size_t bytes, std::stop_token stop) const
{
  check_canceled (stop);
  return claim (new reservation (*this, bytes));
}

template <typename T>
sample_buffer<T>
memory_budget::allocate (pixel_rect bounds, sample_format format,
                         sample_grid grid, std::stop_token stop) const
{
  bounds.validate ();
  grid.validate ();
  const auto row = std::size_t (bounds.width) * format.channels ();
  if (row > INT_MAX / sizeof (T) / bounds.height)
    throw std::length_error ("image exceeds Halide buffer limit");
  const auto count = row * bounds.height;
  const auto bytes = count * sizeof (T);
  auto held = reserve (bytes, stop);
  auto *data
      = static_cast<T *> (::operator new (bytes, std::align_val_t{ 64 }));
  std::shared_ptr<T[]> owner (data,
                              [held = std::move (held)] (T *p) mutable
                                {
                                  ::operator delete (p,
                                                     std::align_val_t{ 64 });
                                  held.reset ();
                                });
  check_canceled (stop);
  return sample_buffer<T>::borrow (std::move (owner), count, int (row), bounds,
                                   format, grid);
}

template sample_buffer<float>
    memory_budget::allocate<float> (pixel_rect, sample_format, sample_grid,
                                    std::stop_token) const;
template sample_buffer<std::uint16_t> memory_budget::allocate<std::uint16_t> (
    pixel_rect, sample_format, sample_grid, std::stop_token) const;
template sample_buffer<std::uint8_t>
    memory_budget::allocate<std::uint8_t> (pixel_rect, sample_format,
                                           sample_grid, std::stop_token) const;
}
