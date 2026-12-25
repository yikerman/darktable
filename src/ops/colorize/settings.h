/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct colorize_settings
{
  static constexpr auto name = "colorize";
  float hue = 0, saturation = .5f, lightness = 50, source_mix = 50;
};
}
