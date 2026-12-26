/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"
#include "tests/unit/support/operations.h"

using namespace dt;

// the radius is measured at full resolution. a point spreads as far as that,
// and no further than the operation asks for
int
main ()
{
  const blurs_settings p{ 8 };
  for (const double scale : { 1., .5, .25 })
    {
      const int reach = int (8 * scale);
      auto input = image_buffer::allocate (
          { 0, 0, 41, 1 }, { color_model::rgb, channel_role::alpha },
          { scale });
      for (int x = 0; x < 41; ++x)
        for (int c = 0; c < 4; ++c)
          input (x, 0, c) = x == 20 || c == 3;
      const auto out
          = cases::apply (p, input, backend::cpu, memory_budget (SIZE_MAX))
                .pixels;
      for (int x = 0; x < 41; ++x)
        if ((out (x, 0, 0) != 0)
            != (x == 20 || x == 20 - reach || x == 20 + reach))
          return 1;
      if (cases::reach (p, 100, 100, scale) != reach)
        return 2;
    }
}
