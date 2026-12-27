/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct primaries_settings
{
  static constexpr auto name = "primaries";

  float red_hue = 0, red_purity = 0;
  float green_hue = 0, green_purity = 0;
  float blue_hue = 0, blue_purity = 0;
  float achromatic_tint_hue = 0, achromatic_tint_purity = 0;

  bool operator== (const primaries_settings &) const = default;
};
}
