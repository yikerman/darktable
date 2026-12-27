/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/grid.h"

namespace dt
{
struct operation_frame;
namespace ops
{
// mirror input axes first (bits 0 and 1), then exchange them (bit 2)
enum class orientation
{
  upright,
  horizontal,
  vertical,
  half,
  transpose,
  left,
  right,
  transverse,
  automatic
};

struct crop_settings;
void orient_crop (crop_settings &crop, orientation step);

struct flip_settings
{
  static constexpr auto name = "flip";
  static constexpr auto aliases = "rotation|flip|mirror";
  orientation value = orientation::automatic;

  grid_map mapping (const operation_frame &frame) const;
  orientation reset_step (int exif) const;
  flip_settings then (orientation change, int exif) const;
  bool operator== (const flip_settings &) const = default;
};
}
}
