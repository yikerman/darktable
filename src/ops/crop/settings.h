/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/grid.h"
#include "ir/edit_binding.h"

namespace dt
{
// width to height in output pixels, never relative to the orientation of the
// photograph
struct proportion
{
  std::int32_t width = 1, height = 1;
  proportion
  turned () const
  {
    return { height, width };
  }
  bool operator== (const proportion &) const = default;
};

// original and original_turned follow the photograph that the edit is applied
// to
enum class crop_aspect
{
  free,
  original,
  original_turned,
  fixed
};

namespace ops
{
struct crop_settings
{
  static constexpr auto name = "crop";
  // half-open edges in fractions of the input frame
  float left = 0, top = 0, right = 1, bottom = 1;
  // only constrains later changes of the edges
  crop_aspect aspect = crop_aspect::free;
  proportion ratio{}; // for a fixed aspect
  bool operator== (const crop_settings &) const = default;

  // the visible part of the input, at least one sample
  pixel_rect area (pixel_rect input) const;
  pixel_rect sampled_area (const operation_frame &frame) const;
  void set_area (pixel_rect input, pixel_rect area);
};
}
using ops::crop_settings;
}
