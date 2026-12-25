/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/input_kind.h"
#include <cstdint>

namespace dt
{
enum class reconstruction
{
  ppg,
  amaze,
  vng4,
  rcd,
  lmmse,
  rcd_dual,
  amaze_dual,
  vng,
  markesteijn,
  markesteijn3,
  fdc,
  markesteijn_dual,
  monochrome,
  photosites
};

enum class green_match
{
  none,
  local,
  full,
  both
};

struct demosaic
{
  reconstruction method = reconstruction::ppg;
  green_match greens = green_match::none;
  float median = 0, dual_threshold = .2f;
  std::int32_t smooth = 0, refine = 1, fdc_iso = 1600;
  bool sharpen = false;
  float radius = .5f, sensitivity = .4f, boost = 0, center = 0;
  std::int32_t iterations = 8;
  bool gain_map = true;
  bool operator== (const demosaic &) const = default;

  bool
  dual () const
  {
    return method == reconstruction::rcd_dual
           || method == reconstruction::amaze_dual
           || method == reconstruction::markesteijn_dual;
  }

  bool
  passthrough () const
  {
    return method == reconstruction::monochrome
           || method == reconstruction::photosites;
  }

  bool
  valid (input_kind input) const
  {
    if (input == input_kind::rgb)
      return false;
    if (input == input_kind::monochrome
        && method != reconstruction::monochrome)
      return false;
    if (input == input_kind::four_color
        && ((!passthrough () && method != reconstruction::vng4) || sharpen
            || smooth))
      return false;
    const auto unit = [] (float v) { return v >= 0 && v <= 1; };
    return method >= reconstruction::ppg
           && method <= reconstruction::photosites
           && (passthrough ()
               || (input == input_kind::xtrans)
                      == (method >= reconstruction::vng))
           && greens >= green_match::none && greens <= green_match::both
           && (input == input_kind::bayer || greens == green_match::none)
           && unit (median) && unit (dual_threshold) && smooth >= 0
           && smooth <= 5 && refine >= 0 && refine <= 4 && fdc_iso >= 0
           && fdc_iso <= 10000000 && radius >= 0 && radius <= 1.5f
           && unit (sensitivity) && boost >= 0 && boost <= 1.5f
           && unit (center) && iterations >= 1 && iterations <= 25;
  }
};

inline demosaic
default_demosaic (input_kind input)
{
  if (input == input_kind::xtrans)
    return { reconstruction::markesteijn };
  if (input == input_kind::four_color)
    return { reconstruction::vng4 };
  if (input == input_kind::monochrome)
    return { reconstruction::monochrome };
  return { reconstruction::rcd };
}
}
