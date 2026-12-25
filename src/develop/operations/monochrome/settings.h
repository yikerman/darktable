/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/bilateral.h"

namespace dt::ops
{
inline bilateral_grid monochrome_grid(operation_grid grid)
{
  grid.scale = std::min(1., grid.scale);
  return {grid, 20.f, 250.f};
}
}
