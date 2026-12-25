/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct bloom_settings
{
  static constexpr auto name = "bloom";
  float size = 20, threshold = 90, strength = 25;
};
}
