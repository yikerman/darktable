/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/masks/shape.h"

namespace dt::masks
{
enum class pressure_mode
{
  off,
  hardness_relative,
  hardness_absolute,
  opacity_relative,
  opacity_absolute,
  size_relative
};

enum class brush_smoothing
{
  low,
  medium,
  high
};

// capture settings belong to the tool. the edit keeps only the fitted stroke
struct brush
{
  double radius = .05, hardness = .66;
  pressure_mode pressure = pressure_mode::off;
  brush_smoothing smoothing = brush_smoothing::medium;

  float effective_radius () const;
  void adjust (bool change_hardness, bool increase);
  mask_knot sample (mask_point point, float strength) const;
  stroke finish (const stroke &samples) const;
};

void smooth (stroke &s, std::size_t i);
}
