/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct highpass_settings
{
  static constexpr auto name = "highpass";
  float sharpness = 50, contrast = 50;
};
}
