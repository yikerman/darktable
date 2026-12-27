/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/decoders/decoder.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
inline void
set_linear_black (input_facts &f)
{
  const auto average = (f.black[0] + f.black[1] + f.black[2]) / 3;
  f.black[3] = f.floating_raw ? average : std::round (average);
}

inline void
validate_mosaic (const input_facts &facts)
{
  facts.active.validate ();
  if (facts.active.x < 0 || facts.active.y < 0
      || facts.active.x + facts.active.width > facts.full.width
      || facts.active.y + facts.active.height > facts.full.height)
    throw std::invalid_argument ("invalid active sensor area");
  for (float black : facts.black)
    if (!(black >= 0 && black < facts.white))
      throw std::invalid_argument ("invalid sensor levels");

  if (facts.decoder == image_decoder::linear_raw
      || facts.decoder == image_decoder::monochrome)
    return;
  if (facts.fourth)
    {
      const auto &[xyz, neutral] = *facts.fourth;
      auto cell = facts.cfa.sites;
      std::ranges::sort (cell);
      if (cell != std::array<std::uint8_t, 4>{ 0, 1, 2, 3 }
          || !facts.xyz_to_camera || !facts.as_shot_neutral
          || !(neutral > 0 && std::isfinite (neutral))
          || !std::ranges::all_of (xyz,
                                   [] (float v) { return std::isfinite (v); })
          || std::ranges::all_of (xyz, [] (float v) { return v == 0; }))
        throw std::invalid_argument ("invalid four-color sensor calibration");
      return;
    }
  if (facts.xtrans)
    {
      const auto &sites = *facts.xtrans;
      if (std::ranges::count (sites, 0) != 8
          || std::ranges::count (sites, 1) != 20
          || std::ranges::count (sites, 2) != 8)
        throw std::invalid_argument ("invalid X-Trans pattern");
      return;
    }
  constexpr std::array<bayer_pattern, 4> patterns{ { { { 0, 1, 1, 2 } },
                                                     { { 1, 0, 2, 1 } },
                                                     { { 1, 2, 0, 1 } },
                                                     { { 2, 1, 1, 0 } } } };
  if (std::ranges::find (patterns, facts.cfa) == patterns.end ())
    throw std::invalid_argument ("not a Bayer mosaic");
}

bool canonical_camera (input_facts &facts);
decoded_image decode_libraw (const decode_context &ctx, input_facts facts);
}
