/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "imageio/decoders/decoder.h"

#include <algorithm>
#include <stdexcept>

namespace dt
{
inline void validate_mosaic(const input_facts &facts)
{
  facts.active.validate();
  if(facts.active.x < 0 || facts.active.y < 0
     || facts.active.x + facts.active.width > facts.full.width
     || facts.active.y + facts.active.height > facts.full.height)
    throw std::invalid_argument("invalid active sensor area");
  for(float black : facts.black)
    if(!(black >= 0 && black < facts.white)) throw std::invalid_argument("invalid sensor levels");

  if(facts.xtrans)
  {
    const auto &sites = *facts.xtrans;
    if(std::ranges::count(sites, 0) != 8 || std::ranges::count(sites, 1) != 20
       || std::ranges::count(sites, 2) != 8)
      throw std::invalid_argument("invalid X-Trans pattern");
    return;
  }
  constexpr std::array<bayer_pattern, 4> patterns{{
    {{0, 1, 1, 2}}, {{1, 0, 2, 1}}, {{1, 2, 0, 1}}, {{2, 1, 1, 0}}
  }};
  if(std::ranges::find(patterns, facts.cfa) == patterns.end())
    throw std::invalid_argument("not a Bayer mosaic");
}

decoded_image decode_libraw(const decode_context &ctx, input_facts facts);
}
