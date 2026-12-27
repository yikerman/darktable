/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct hotpixels_settings
{
  static constexpr auto name = "hotpixels";

  float strength = .25f, threshold = .05f;
  bool markfixed = false, permissive = false;

  bool operator== (const hotpixels_settings &) const = default;

  bool
  preview_variant () const
  {
    return markfixed && strength > 0;
  }
};

inline constexpr int hotpixels_mark_reach = 10;
}
