/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct soften_settings
{
  static constexpr auto name = "soften";
  float size = 50, saturation = 100, brightness = .33f, amount = 50;
};
}
