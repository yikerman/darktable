/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct nlmeans_settings
{
  static constexpr auto name = "nlmeans";
  static constexpr auto aliases = "denoise (non-local means)";
  float radius = 2, strength = 50, luma = .5f, chroma = 1;
};
}
