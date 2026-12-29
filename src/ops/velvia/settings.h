/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct velvia_settings
{
  static constexpr auto name = "velvia";
  static constexpr auto aliases = "saturation";
  float strength = 25, bias = 1;
};
}
