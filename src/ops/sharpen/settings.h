/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
struct sharpen_settings
{
  static constexpr auto name = "sharpen";
  float radius = 2, amount = .5f, threshold = .5f;

  static constexpr int max_reach = 12;

  int
  reach (const operation_frame &frame) const
  {
    const int samples = int (
        std::ceil (std::min (double (max_reach), 2.5 * radius * frame.scale)));
    return amount == 0 || frame.bounds.width <= 2 * samples
                   || frame.bounds.height <= 2 * samples
               ? 0
               : samples;
  }
};
}
