/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt
{
// edits constrain the sampling pattern independently of file and decoder
enum class input_kind
{
  rgb,
  bayer,
  xtrans,
  four_color,
  monochrome,
  linear_raw
};

// what a file records about the colors of its sensor. the samples of other
// kinds have a color without it
enum class sensor_color
{
  unknown,    // no camera matrix
  calibrated, // but not the light of the scene
  as_shot
};

// what an edit has to know of its original
struct input_traits
{
  input_kind kind = input_kind::rgb;
  sensor_color color = sensor_color::as_shot;

  // whether the samples are responses of different color filters
  constexpr bool
  color_sensor () const
  {
    return kind != input_kind::rgb && kind != input_kind::monochrome;
  }
  constexpr bool operator== (const input_traits &) const = default;
};
}
