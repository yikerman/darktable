/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/bilateral.h"

namespace dt::ops
{
struct monochrome_settings
{
  static constexpr auto name = "monochrome";
  float highlights = 0, a = 0, b = 0, size = 2;
};

inline bilateral_grid
monochrome_grid (operation_frame frame)
{
  frame.scale = std::min (1., frame.scale);
  return { frame, 20.f, 250.f };
}
}
