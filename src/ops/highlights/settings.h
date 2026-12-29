/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
enum class highlight_method
{
  clip,
  lch,
  inpaint,
  laplacian,
  segments,
  opposed
};
enum class rebuild
{
  off,
  generic,
  flat_generic,
  small,
  large,
  flat_small,
  flat_large
};
enum class highlight_mask
{
  off,
  combine,
  candidating,
  strength,
  clipped
};

struct highlights_view
{
  highlight_mask mask = highlight_mask::off;
  bool
  monitor_codes () const
  {
    return mask != highlight_mask::off;
  }
};

struct highlights_settings
{
  static constexpr auto name = "highlights";
  highlight_method mode = highlight_method::clip;
  float clip = 1;
  int combine = 2;
  float candidating = .4f;
  rebuild recovery = rebuild::off;
  float strength = 0, noise_level = 0;
  int iterations = 30;
  float solid_color = 0;
  int scales = 6;

  highlight_method method (input_kind kind) const;
  sensor_levels saturation (input_kind kind, const sensor_levels &input) const;
  bool operator== (const highlights_settings &) const = default;
};
}
