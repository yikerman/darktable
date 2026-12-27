/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
enum class cacorrectrgb_guide
{
  red,
  green,
  blue
};

enum class cacorrectrgb_mode
{
  standard,
  darken,
  brighten
};

struct cacorrectrgb_settings
{
  static constexpr auto name = "cacorrectrgb";
  cacorrectrgb_guide guide_channel = cacorrectrgb_guide::green;
  float radius = 5, strength = .5f;
  cacorrectrgb_mode mode = cacorrectrgb_mode::standard;
  bool refine_manifolds = false;
};
}
