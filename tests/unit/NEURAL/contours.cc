/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/mask_resize.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace dt;

int
main ()
{
  const pixel_rect b{ 2, 3, 95, 51 };
  auto image = image_buffer::allocate (
      b, { color_model::none, channel_role::coverage });
  for (int y = 0; y < b.height; ++y)
    for (int x = 0; x < b.width; ++x)
      {
        float value = 0;
        if (x > 4 && x < 42 && y > 3 && y < 46
            && !(x > 13 && x < 23 && y > 7 && y < 38))
          value = .5f;
        if (x >= 60 && x < 63 && y >= 10 && y < 13)
          value = .75f;
        image (x + b.x, y + b.y) = value;
      }
  auto check = [&] (float threshold, int cleanup, std::size_t count, int holes,
                    bool below = false)
    {
      auto paths = masks::trace_coverage (image, threshold, cleanup, 0, .0005f,
                                          below);
      if (paths.size () != count
          || std::ranges::count (paths, true, &masks::contour::hole) != holes)
        throw std::runtime_error ("unexpected mask contours");
      for (auto &c : paths)
        if (!valid_shape (c.path) || !c.path.closed)
          throw std::runtime_error ("invalid path");
    };
  check (.5f, 8, 3, 1);
  check (.5f, 9, 2, 1);
  check (.5f, 10, 2, 1);
  check (std::nextafter (.5f, 1.f), 8, 1, 0);
  check (std::nextafter (.5f, 0.f), 8, 3, 1);
  check (.75f, 8, 1, 0);
  check (std::nextafter (.75f, 1.f), 8, 0, 0);
  check (.75f, 8, 2, 1, true);
  check (std::nextafter (.75f, 1.f), 8, 1, 0, true);
  check (std::nextafter (.75f, 0.f), 8, 2, 1, true);
}
