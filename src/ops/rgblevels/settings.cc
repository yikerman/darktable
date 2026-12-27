/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace dt::ops
{
level_points
move_level (level_points levels, unsigned handle, float position)
{
  constexpr float gap = .05f;
  const auto [black, gray, white] = levels;
  if (handle == 1)
    {
      if (white - black >= 2 * gap)
        levels[1] = std::clamp (position, black + gap, white - gap);
      return levels;
    }

  // retaining the gray fraction fixes the minimum width from both gaps
  const auto fraction = (gray - black) / (white - black);
  const auto nearest = std::min (fraction, 1 - fraction);
  if (nearest == 0)
    return levels;
  const auto width = gap / nearest;
  const auto low = handle == 0 ? 0.f : std::max (0.f, black + width);
  const auto high = handle == 0 ? std::min (1.f, white - width) : 1.f;
  if (low <= high)
    {
      levels[handle] = std::clamp (position, low, high);
      levels[1] = std::lerp (levels[0], levels[2], fraction);
    }
  return levels;
}

level_points
pick_level (level_points levels, unsigned handle, float sample)
{
  if (!std::isfinite (sample))
    return levels;
  const auto [black, gray, white] = levels;
  constexpr auto epsilon = std::numeric_limits<float>::epsilon ();
  if (handle == 0)
    levels[0]
        = sample > gray || sample == white
              ? std::min (gray - epsilon, std::nextafter (gray, -INFINITY))
              : sample;
  else if (handle == 1)
    {
      if (sample >= black && sample <= white)
        levels[1] = sample;
    }
  else
    levels[2]
        = sample < gray || sample == black
              ? std::max (gray + epsilon, std::nextafter (gray, INFINITY))
              : sample;
  return levels;
}

std::optional<level_points>
automatic_levels (float low, float high)
{
  if (!std::isfinite (low) || !std::isfinite (high))
    return std::nullopt;
  low = std::clamp (low, 0.f, 1.f);
  high = std::clamp (high, 0.f, 1.f);
  if (low < high)
    return level_points{ low, std::midpoint (low, high), high };
  return std::nullopt;
}

using s = rgblevels_settings;
extern const operation_spec rgblevels_spec = operation_definition<s>{
  .label = N_ ("rgb levels"),
  .model = color_model::rgb,
  .fields
  = { { .key = "mode",
        .value = &s::mode,
        .label = N_ ("mode"),
        .choices
        = { N_ ("rgb, linked channels"), N_ ("rgb, independent channels") },
        .tooltip = N_ ("choose between linked and independent channels") },
      { .key = "preserve_colors",
        .value = &s::preserve,
        .label = N_ ("preserve colors"),
        .choices
        = { N_ ("none"), N_ ("luminance"), N_ ("max RGB"), N_ ("average RGB"),
            N_ ("sum RGB"), N_ ("norm RGB"), N_ ("basic power") },
        .tooltip = N_ ("method to preserve colors when applying contrast") },
      { .key = "red",
        .value = [] (auto &p) -> auto & { return p.levels[0]; },
        .label = N_ ("red levels"),
        .hidden = true },
      { .key = "green",
        .value = [] (auto &p) -> auto & { return p.levels[1]; },
        .label = N_ ("green levels"),
        .hidden = true },
      { .key = "blue",
        .value = [] (auto &p) -> auto & { return p.levels[2]; },
        .label = N_ ("blue levels"),
        .hidden = true } },
  .valid =
      [] (const s &p)
    {
      return std::ranges::all_of (p.levels,
                                  [] (const auto &points)
                                    {
                                      const auto [low, mid, high] = points;
                                      return low < high && low <= mid
                                             && mid <= high
                                             && std::isfinite (high - low);
                                    });
    },
  .order = 43,
  .reading = reading_domain::complete_input
};
}
