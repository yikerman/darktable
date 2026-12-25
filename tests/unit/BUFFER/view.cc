/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/buffer.h"
#include "dt_hl_exposure_cpu.h"

#include <climits>
#include <stdexcept>

using namespace dt;

template <typename E, typename F>
static bool
_rejects (F operation)
{
  try
    {
      operation ();
    }
  catch (const E &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  constexpr pixel_rect full{ 7, 13, 5, 3 }, tile{ 9, 14, 3, 2 };
  constexpr sample_grid grid{ .5, .25, -.25 };
  constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
  constexpr sample_format coverage{ color_model::none,
                                    channel_role::coverage };
  constexpr int stride = 23, capacity = 2 * stride + 20;
  std::weak_ptr<float[]> owner;
  {
    auto crop = [&]
      {
        auto samples = std::make_shared<float[]> (capacity);
        owner = samples;
        samples[stride + 8] = -.125f;
        samples[capacity - 2] = 2.f;
        return image_buffer::borrow (samples, capacity, stride, full, rgba,
                                     grid)
            .crop (tile);
      }();
    if (owner.expired () || crop.bounds () != tile || crop.grid () != grid
        || crop.format () != rgba || crop.row_stride () != stride
        || crop.channels () != 4)
      return 1;
    if (crop (9, 14) != -.125f || crop (11, 15, 2) != 2.f)
      return 2;
    crop (9, 14) = -.25f;
    if (owner.lock ()[stride + 8] != -.25f)
      return 3;
    const auto rows = std::as_const (crop).samples ();
    if (rows.extent (0) != 2 || rows.extent (1) != 3 || rows.extent (2) != 4
        || &rows[0, 0, 0] != &crop (9, 14)
        || &rows[1, 2, 3] != &crop (11, 15, 3))
      return 15;
    crop.samples ()[1, 2, 2] = 3;
    if (crop (11, 15, 2) != 3)
      return 16;
    crop (11, 15, 2) = 2;
    auto result = image_buffer::allocate (tile, rgba, grid);
    if (reinterpret_cast<std::uintptr_t> (result.raw ()->host) % 64)
      return 4;
    if (dt_hl_exposure_cpu (crop.raw (), 0.f, 2.f, result.raw ()))
      return 5;
    if (result (9, 14) != -.5f || result (11, 15, 2) != 4.f)
      return 6;
    if (!_rejects<std::out_of_range> ([&] { crop (8, 14); })
        || !_rejects<std::out_of_range> ([&] { crop (11, 15, 4); })
        || !_rejects<std::out_of_range> ([&] { crop.crop (full); }))
      return 7;
  }
  if (!owner.expired ())
    return 8;

  auto plane = image_buffer::allocate (full, coverage).crop (tile);
  plane (10, 14) = .375f;
  const auto alias = plane;
  if (plane.channels () != 1 || plane.row_stride () != 5
      || alias (10, 14) != .375f || alias.raw () != plane.raw ()
      || !alias.raw ()->host_dirty ())
    return 9;
  auto mosaic = sample_buffer<std::uint16_t>::allocate (
      full, { color_model::none, channel_role::sensor });
  if (mosaic.raw ()->type != halide_type_of<std::uint16_t> ()
      || mosaic.channels () != 1 || mosaic.format () == coverage)
    return 10;

  for (auto format :
       { sample_format{ color_model::rgb, channel_role::padding },
         sample_format{ color_model::lab, channel_role::alpha },
         sample_format{ color_model::cmyk, channel_role::ink } })
    {
      auto image = image_buffer::allocate (full, format);
      if (image.channels () != 4 || image.format () != format
          || image.format () == rgba)
        return 11;
    }

  if (!_rejects<std::bad_alloc> (
          [&] { image_buffer::allocate (full, rgba, grid, 239); }))
    return 12;
  image_buffer::allocate (full, rgba, grid, 240);
  if (!_rejects<std::length_error> (
          [&] { image_buffer::allocate ({ 0, 0, INT_MAX, 2 }, rgba); })
      || !_rejects<std::length_error> (
          [&] { image_buffer::allocate ({ 0, 0, 1, INT_MAX }, rgba); }))
    return 13;
  auto data = std::make_shared<float[]> (capacity);
  const std::shared_ptr<float[]> unowned (std::shared_ptr<float[]> (),
                                          data.get ());
  if (!_rejects<std::invalid_argument> (
          [&]
            { image_buffer::borrow (unowned, capacity, stride, full, rgba); })
      || !_rejects<std::invalid_argument> (
          [&]
            { image_buffer::borrow (data, capacity - 1, stride, full, rgba); })
      || !_rejects<std::invalid_argument> (
          [&] { image_buffer::borrow (data, capacity, 19, full, rgba); })
      || !_rejects<std::invalid_argument> (
          [&] { image_buffer::allocate ({ INT_MAX, 1, 1, 1 }, coverage); })
      || !_rejects<std::invalid_argument> (
          [&] { image_buffer::allocate (full, rgba, { 0 }); })
      || !_rejects<std::invalid_argument> (
          [&]
            {
              image_buffer::allocate (
                  full, { color_model::cmyk, channel_role::alpha });
            }))
    return 14;
}
