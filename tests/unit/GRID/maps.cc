/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/grid.h"

#include <cmath>

using namespace dt;

int
main ()
{
  constexpr bayer_pattern rggb{ { 0, 1, 1, 2 } };
  if (rggb.filters () != 0x94949494u)
    return 1;
  constexpr pixel_rect area{ 3, 5, 3, 2 };
  // original rows 012, 345. read the oriented output left to right.
  constexpr const char *orientations[]
      = { "012345", "210543", "543210", "345012",
          "031425", "304152", "524130", "251403" };
  for (int orientation = 1; orientation <= 8; ++orientation)
    {
      grid_map map (area, orientation);
      const auto b = map.bounds ();
      if (b.width != (orientation > 4 ? 2 : 3) || b.height != 6 / b.width)
        return 2;
      const auto pattern = map.oriented (rggb);
      for (int i = 0; i < 6; ++i)
        {
          const int index = orientations[orientation - 1][i] - '0';
          const int x = area.x + index % 3, y = area.y + index / 3;
          const int u = i % b.width, v = i / b.width;
          if (map.required ({ u, v, 1, 1 }) != pixel_rect{ x, y, 1, 1 })
            return 3;
          if (pattern.at (u, v) != rggb.at (x, y))
            return 4;
          for (double scale : { .3, .5, 1., 1.75, 2. })
            {
              grid_map scaled (area, orientation, { scale, .125, -.25 });
              const auto point = scaled.forward ({ double (x), double (y) });
              if (std::abs (point.x - ((u + .375) * scale - .5)) > 1e-10
                  || std::abs (point.y - ((v + .75) * scale - .5)) > 1e-10)
                return 5;
              const auto back = scaled.reverse (point);
              if (std::abs (back.x - x) > 1e-10
                  || std::abs (back.y - y) > 1e-10)
                return 6;
              if (scaled.required (scaled.bounds ()) != area)
                return 7;
            }
        }
    }
  grid_map crop ({ 1, 1, 5, 3 }, 6);
  if (crop.oriented (rggb).sites[0] != 2
      || crop.required ({ 0, 0, 1, 5 }) != pixel_rect{ 1, 3, 5, 1 })
    return 8;
  if (crop.required ({ 4, 0, 1, 5 })
      || crop.required ({ 0, 0, 1, 1 }, 1) != pixel_rect{ 1, 2, 2, 2 })
    return 9;
}
