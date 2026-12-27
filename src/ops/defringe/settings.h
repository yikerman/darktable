/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
enum class defringe_mode
{
  global_average,
  local_average,
  static_threshold
};

struct defringe_settings
{
  static constexpr auto name = "defringe";
  static constexpr auto aliases = "chromatic aberrations";
  defringe_mode op_mode = defringe_mode::global_average;
  float radius = 4, thresh = 20;
};
}
