/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
struct scalepixels_settings
{
  static constexpr auto name = "scalepixels";
  float pixel_aspect_ratio = 1;
};

struct pixel_aspect_grid
{
  output_area output;
  bool vertical;
  int first, extent, output_first, output_extent, direction;
  float source_step;
  int input_anchor, output_anchor;

  static constexpr int support = 3;

  pixel_aspect_grid (const scalepixels_settings &settings,
                     const operation_frame &frame);
  double forward (double p) const;
  double reverse (double q) const;
  input_area needs (output_area window) const;
};
}
