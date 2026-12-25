/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct splittoning_settings
{
  static constexpr auto name = "splittoning";
  float shadow_hue = 0, shadow_saturation = .5f;
  float highlight_hue = .2f, highlight_saturation = .5f;
  float balance = 50, compress = 33;
};
}
