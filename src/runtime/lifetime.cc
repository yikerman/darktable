/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/lifetime.h"

#include <algorithm>
#include <climits>
#include <mutex>
#include <new>

namespace dt
{
struct memory_budget::pool
{
  explicit pool (std::size_t capacity) : capacity (capacity) {}
  const std::size_t capacity;
  std::mutex mutex;
  std::size_t used = 0, peak = 0;
};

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

memory_budget::reservation::reservation (std::shared_ptr<pool> owner,
                                         std::size_t count)
    : state (std::move (owner)), bytes (count)
{
  std::lock_guard lock (state->mutex);
  if (bytes > state->capacity - state->used)
    throw std::bad_alloc ();
  state->used += bytes;
  state->peak = std::max (state->peak, state->used);
}

memory_budget::reservation::~reservation ()
{
  std::lock_guard lock (state->mutex);
  state->used -= bytes;
}

memory_budget::claim
memory_budget::reserve (std::size_t bytes, std::stop_token stop) const
{
  check_canceled (stop);
  return claim (new reservation (state, bytes));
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
