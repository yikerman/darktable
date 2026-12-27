/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/blurs/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

using namespace dt;

int
main ()
{
  constexpr pixel_rect frame{ 3, 5, 11, 7 };
  auto image = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = 5; y < 12; ++y)
    for (int x = 3; x < 14; ++x)
      for (int c = 0; c < 4; ++c)
        image (x, y, c) = c == 3 ? .25f : float (x == 3 && y == 5);
  const memory_budget pool (1 << 20);
  const auto apply = [&] (const settings &p, const image_buffer &input)
    { return cases::apply (p, input, backend::cpu, pool, frame).pixels; };
  const auto filtered = apply (blurs_settings{ .legacy_radius = 1 }, image);
  if (filtered (3, 5) != .5625f || filtered (4, 6) != .0625f
      || filtered (4, 6, 3) != .25f)
    return 1;

  // rows with what they need are rows of the whole
  for (int radius : { 1, 2 })
    {
      const blurs_settings blur{ .legacy_radius = radius };
      const auto all = apply (blur, filtered);
      for (int y = 11; y >= 5; --y)
        {
          const pixel_rect row{ 3, y, 11, 1 };
          const auto halo = cases::needs (blur, frame, row);
          if (halo.height
              != std::min (11, y + radius) - std::max (5, y - radius) + 1)
            return 2;
          const auto part = apply (blur, filtered.crop (halo));
          for (int x = 3; x < 14; ++x)
            if (part (x, y) != all (x, y) || part (x, y, 3) != .25f)
              return 3;
        }
    }
  edit value{};
  value.stack = { { instance_id{ 1 }, blurs_settings{} },
                  { instance_id{ 2 }, blurs_settings{ .legacy_radius = 2 } } };
  if (*decode_edit (encode_edit (cases::valid (value))) != value)
    return 4;
}
