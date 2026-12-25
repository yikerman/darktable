/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include <stdexcept>

namespace dt
{
struct mosaic_pattern
{
  std::uint32_t filters = 0;
  std::array<std::uint32_t, 3> words{};
  int green_x = 0, green_y = 0;
  int colors = 3;

  mosaic_pattern () = default;
  explicit mosaic_pattern (const input_facts &facts)
      : filters (facts.cfa.filters ()),
        colors (facts.kind () == input_kind::four_color ? 4 : 3)
  {
    if (!facts.xtrans)
      return;
    filters = 9;
    const auto &sites = *facts.xtrans;
    // two rows per word, indexed by absolute coordinates in kernels/cfa.h
    for (unsigned i = 0; i < 36; ++i)
      words[i / 12] |= std::uint32_t (sites[i]) << (2 * (i % 12));
    for (int i = 0; i < 18; ++i)
      {
        if (i % 6 >= 3 || sites[i] != 1 || sites[i + 1] == 1
            || sites[i + 2] == 1)
          continue;
        green_x = i % 6;
        green_y = i / 6;
        return;
      }
    throw std::invalid_argument ("X-Trans pattern has no solitary green site");
  }
};
}
