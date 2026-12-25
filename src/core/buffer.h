/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include "core/coords.hpp"

#include <HalideRuntime.h>
#include <cstddef>
#include <cstdint>
#include <mdspan>
#include <memory>
#include <type_traits>

namespace dt
{
// the center of sample x is (x + 0.5) / scale + offset_x in the full image
struct sample_grid
{
  double scale = 1, offset_x = 0, offset_y = 0;
  void validate () const;
  bool operator== (const sample_grid &) const = default;
};

enum class channel_role
{
  alpha,
  padding,
  coverage,
  sensor,
  ink,
  gamut
};

struct sample_format
{
  color_model model;
  channel_role role;
  int channels () const;
  bool operator== (const sample_format &) const = default;
};

// copies share one Halide descriptor, including its device and dirty flags.
// crop creates a distinct descriptor over the same host samples. for an image
// of a device_chain see window_of() in runtime/spatial.h
template <typename T> class sample_buffer
{
  static_assert (std::is_same_v<T, float> || std::is_same_v<T, std::uint16_t>
                 || std::is_same_v<T, std::uint8_t>);
  struct view;
  std::shared_ptr<view> data;
  explicit sample_buffer (std::shared_ptr<view> data);

public:
  static sample_buffer allocate (pixel_rect bounds, sample_format format,
                                 sample_grid grid = {},
                                 std::size_t byte_limit = SIZE_MAX);

  // storage keeps the first valid sample alive. capacity and stride are in
  // elements
  static sample_buffer borrow (std::shared_ptr<T[]> storage,
                               std::size_t capacity, int row_stride,
                               pixel_rect bounds, sample_format format,
                               sample_grid grid = {});

  pixel_rect bounds () const;
  sample_grid grid () const;
  sample_format format () const;
  int channels () const;
  int row_stride () const;
  sample_buffer crop (pixel_rect region) const;

  // rows, columns and channels, each from zero. for host code that walks
  // over all samples. it lives as long as the buffer
  template <typename U>
  using samples_view
      = std::mdspan<U, std::dextents<int, 3>, std::layout_stride>;
  samples_view<T> samples () &;
  samples_view<const T> samples () const &;
  void samples () const && = delete;

  T &operator() (int x, int y, int c = 0);
  const T &operator() (int x, int y, int c = 0) const;

  // expires with the last copy. no other image gets the address of raw()
  // while somebody holds it
  std::weak_ptr<const void>
  lifetime () const
  {
    return data;
  }

  // AOT calls can update residency even on inputs. retain the view through
  // completion.
  halide_buffer_t *raw () const &;
  halide_buffer_t *raw () const && = delete;
};

using image_buffer = sample_buffer<float>;
}
