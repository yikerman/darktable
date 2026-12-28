/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <cstdint>

namespace dt::ops
{
struct colorequal_settings
{
  static constexpr auto name = "colorequal";
  static constexpr auto aliases = "color zones|hsl";
  static constexpr std::array<std::array<const char *, 8>, 3> keys{
    { { "hue_red", "hue_orange", "hue_yellow", "hue_green", "hue_cyan",
        "hue_blue", "hue_lavender", "hue_magenta" },
      { "sat_red", "sat_orange", "sat_yellow", "sat_green", "sat_cyan",
        "sat_blue", "sat_lavender", "sat_magenta" },
      { "bright_red", "bright_orange", "bright_yellow", "bright_green",
        "bright_cyan", "bright_blue", "bright_lavender", "bright_magenta" } }
  };

  // offsets from neutral in degrees for hue and fractions for both gains
  using nodes = std::array<float, 8>;
  std::array<nodes, 3> curves{};
  float hue_shift = 0, white_level = 1, smoothing_hue = 1;
  bool use_filter = true;
  float chroma_size = 1.5f, threshold = .1f, contrast = 0, param_size = 1;

  using table = std::array<float, 512>;
  table interpolate (int channel) const;
  nodes weights (float degrees) const;
  void adjust (int channel, float degrees, float steps, bool weighted);
  bool operator== (const colorequal_settings &) const = default;
};

struct colorequal_view
{
  std::int32_t channel = 0;
  bool weighting = false;
  bool
  monitor_codes () const
  {
    return true;
  }
};
}
