/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"

#include <numbers>

namespace dt::ops
{
struct graduatednd_settings
{
  static constexpr auto name = "graduatednd";
  float density = 1, hardness = 0, rotation = 0, offset = 50;
  float hue = 0, saturation = 0;

  // the line in normalized input axes satisfies n · (p - center) = level
  pixel_point
  normal () const
  {
    const double angle = rotation * (std::numbers::pi / 180);
    return { -std::sin (angle), std::cos (angle) };
  }

  double
  level () const
  {
    return offset / 100. - .5;
  }
};
}
