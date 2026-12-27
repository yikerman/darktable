/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
enum class canvas_color
{
  green,
  red,
  blue,
  black,
  white
};

struct enlargecanvas_settings
{
  static constexpr auto name = "enlargecanvas";
  static constexpr auto aliases = "composition|expand|extend";

  float percent_left = 0, percent_right = 0, percent_top = 0,
        percent_bottom = 0;
  canvas_color color = canvas_color::green;

  frame_change geometry (const operation_frame &frame) const;
};
}
