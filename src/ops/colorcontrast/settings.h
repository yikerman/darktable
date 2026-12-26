/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct colorcontrast_settings
{
  static constexpr auto name = "colorcontrast";
  static constexpr const char *aliases = "saturation";
  float a_steepness = 1, b_steepness = 1;
};
}
