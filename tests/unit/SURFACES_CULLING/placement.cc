/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/contract.hpp"
#include "ui/dtgtk/culling.hpp"

#include <array>

using namespace dt;

static void
_place (std::span<const double> aspects, int width, int height,
        std::span<const tile_placement> expected)
{
  const auto actual = pack_comparison (aspects, width, height);
  post (actual.size () == expected.size ());
  for (std::size_t i = 0; i < expected.size (); ++i)
    {
      post (actual[i].x == expected[i].x && actual[i].y == expected[i].y);
      post (actual[i].width == expected[i].width
            && actual[i].height == expected[i].height);
    }
}

int
main ()
{
  // the unit sizes are 250x40, 50x200 and 125x80. the stack gains
  // 20% in each dimension. the layout leaves one unit between photos
  _place (std::array{ 6.25, .25, 1.5625 }, 702, 400,
          std::array{ tile_placement{ 0, 54, 600, 96 },
                      tile_placement{ 602, 0, 100, 400 },
                      tile_placement{ 150, 152, 300, 192 } });
  _place (std::array{ 6.25, .25, 1.5625 }, 1404, 800,
          std::array{ tile_placement{ 0, 108, 1200, 192 },
                      tile_placement{ 1204, 0, 200, 800 },
                      tile_placement{ 300, 304, 600, 384 } });

  _place (std::array{ 1., 1., 1., 1. }, 402, 402,
          std::array{ tile_placement{ 0, 0, 200, 200 },
                      tile_placement{ 202, 0, 200, 200 },
                      tile_placement{ 0, 202, 200, 200 },
                      tile_placement{ 202, 202, 200, 200 } });
  _place (std::array{ .25 }, 702, 400,
          std::array{ tile_placement{ 301, 0, 100, 400 } });
  _place ({}, 702, 400, {});
}
