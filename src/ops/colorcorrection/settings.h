/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct colorcorrection_settings
{
  static constexpr auto name = "colorcorrection";
  static constexpr float chroma_limit = 40;
  float hia = 0, hib = 0, loa = 0, lob = 0;
  float saturation = 1;
};
}
