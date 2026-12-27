/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
enum class color_precedence
{
  none,
  chroma,
  hue
};

struct colorreconstruct_settings
{
  static constexpr auto name = "colorreconstruct";
  float threshold = 100, spatial = 400, range = 10;
  color_precedence precedence = color_precedence::none;
  float hue = .66f;
};
}
