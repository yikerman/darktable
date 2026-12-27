/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
enum class shadhi_filter
{
  gaussian,
  bilateral
};

struct shadhi_settings
{
  static constexpr auto name = "shadhi";
  float shadows = 50, highlights = -50, whitepoint = 0;
  shadhi_filter algorithm = shadhi_filter::bilateral;
  float radius = 100, compress = 50;
  float shadows_ccorrect = 100, highlights_ccorrect = 50;

  bool
  adjusts_tones () const
  {
    return shadows != 0 || highlights != 0;
  }
};
}
