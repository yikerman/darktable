/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdint>

namespace dt::ops
{
enum class lowpass_filter
{
  gaussian,
  bilateral
};

struct lowpass_settings
{
  static constexpr auto name = "lowpass";
  float radius = 10;
  lowpass_filter algorithm = lowpass_filter::gaussian;
  float contrast = 1, brightness = 0, saturation = 1;
  bool unbound = true;
  std::int32_t order = 0;
};
}
