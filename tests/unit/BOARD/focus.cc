/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/focus.h"

#include <cmath>

using namespace dt;
int
main ()
{
  auto image = image_buffer::allocate (
      { 0, 0, 256, 128 }, { color_model::rgb, channel_role::alpha });
  for (bool step : { false, true })
    for (bool sharp : { true, false })
      {
        for (int y = 0; y < 128; ++y)
          for (int x = 0; x < 256; ++x)
            {
              const double edge
                  = step    ? (sharp ? (x >= 128)
                                     : .5 + .5 * std::erf ((x - 128) / 14.))
                    : sharp ? (x == 128)
                            : std::exp (-std::pow ((x - 128) / 14., 2));
              for (int c = 0; c < 3; ++c)
                image (x, y, c) = .15 + .75 * edge;
              image (x, y, 3) = .75;
            }
        const auto output = focus_peaking (image, false);
        bool marked = false;
        for (int x = 124; x <= 132; ++x)
          {
            marked |= output (x, 64, 0) != output (x, 64, 2);
            if (output (x, 64, 3) != .75)
              return 1;
          }
        if (!step && marked != sharp)
          return sharp ? 2 : 3;
        if (detect_focus (image, false).empty () == sharp)
          return sharp ? 4 : 5;
      }
}
