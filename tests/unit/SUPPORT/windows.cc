/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/support.h"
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
  const auto filtered = apply_blur (image, blur{}, frame);
  if (filtered (3, 5) != .5625f || filtered (4, 6) != .0625f
      || filtered (4, 6, 3) != .25f)
    return 1;

  const clone_patch a{ 7, 8, 2, 2, 3, 5 }, b{ 12, 10, 2, 2, 7, 8 };
  constexpr pixel_rect tile{ 12, 10, 1, 1 };
  const auto second = cases::needs (b, frame, tile);
  const auto first = cases::needs (a, frame, second);
  if (second != pixel_rect{ 7, 8, 6, 3 } || first != pixel_rect{ 3, 5, 10, 6 })
    return 2;
  const auto chain
      = apply_clone (apply_clone (image.crop (first), a, second), b, tile);
  if (chain (12, 10) != 1 || chain (12, 10, 3) != .25f || image (12, 10) != 0)
    return 3;
  if (cases::needs (demosaic{}, frame, tile) != frame)
    return 4;
  constexpr seeded_noise noise{ 842, .02f };
  const auto all = apply_noise (filtered, noise, frame);
  for (int y = 11; y >= 5; --y)
    {
      pixel_rect row{ 3, y, 11, 1 };
      const auto halo = cases::needs (blur{}, frame, row);
      const auto part = apply_noise (
          apply_blur (image.crop (halo), blur{}, row), noise, row);
      for (int x = 3; x < 14; ++x)
        if (part (x, y) != all (x, y) || part (x, y, 3) != .25f)
          return 5;
    }
  if (apply_noise (filtered, { 843, .02f }, frame) (7, 7) == all (7, 7))
    return 6;
  edit value{};
  value.stack = { { instance_id{ 1 }, blur{} },
                  { instance_id{ 2 }, a },
                  { instance_id{ 3 }, b },
                  { instance_id{ 4 }, noise } };
  if (decode_edit (encode_edit (value)) != value)
    return 7;
}
