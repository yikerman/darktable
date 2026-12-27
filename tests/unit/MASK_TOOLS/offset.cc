/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/mask_resize.h"
#include "tests/unit/support/profile.h"
#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;

static void
check (bool condition,
       std::source_location at = std::source_location::current ())
{
  if (!condition)
    {
      std::fprintf (stderr, "mask offset failed at %u\n", at.line ());
      std::abort ();
    }
}

int
main (int argc, char **argv)
{
  cases::profile profile;
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  memory_budget budget (128 * 1024 * 1024);
  const pixel_rect bounds{ 0, 0, 31, 23 };
  const auto inside = [] (int x, int y)
    {
      return x >= 5 && x <= 25 && y >= 3 && y <= 18
             && (x < 12 || x > 18 || y >= 12);
    };
  auto input = image_buffer::allocate (
      bounds, { color_model::none, channel_role::coverage });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      input (x, y) = inside (x, y);
  for (const double shift : { .5, 1., 2., 2.25, 4., -1., -2., -2.25, -6. })
    {
      const auto actual = run_device (
          target, budget, {}, [&] (device_chain &chain)
            { return masks::offset_plane (chain, input, shift); });
      check (actual.stats.target == target);
      for (int y = 0; y < bounds.height; ++y)
        for (int x = 0; x < bounds.width; ++x)
          {
            bool near = false;
            for (int j = 0; j < bounds.height; ++j)
              for (int i = 0; i < bounds.width; ++i)
                if (inside (i, j) == (shift > 0)
                    && (i - x) * (i - x) + (j - y) * (j - y) <= shift * shift)
                  near = true;
            check (actual.pixels (x, y) == float (near == (shift > 0)));
          }
    }
  auto empty = image_buffer::allocate ({ 0, 0, 1, 1 }, input.format ());
  empty (0, 0) = 0;
  auto blank
      = run_device (target, budget, {}, [&] (device_chain &chain)
                      { return masks::offset_plane (chain, empty, 5000); });
  check (blank.stats.target == target && blank.pixels (0, 0) == 0);
  const pixel_rect image{ 40, 50, 120, 90 };
  stroke path{ { { { -.1f, .1f }, .05f },
                 { { .4f, .1f }, .05f },
                 { { .4f, .6f }, .05f },
                 { { -.1f, .6f }, .05f } },
               true };
  check (std::abs (masks::path_extent (path, image) - 60) < .0001);
  const auto canvas = masks::grid (path, image, 5, 512);
  check (masks::grid (path, image, -5, 512).raster == canvas.raster);
  check (canvas.scale == 2 && canvas.x < -12);
  const auto expanded = run_device (
      target, budget, {}, [&] (device_chain &chain)
        { return masks::offset_plane (chain, path, canvas, 5); });
  check (expanded.stats.target == target);
  const auto at = [&] (int x, int y) { return expanded.pixels (x, y); };
  check (at (0, 40) == 0 && at (5, 40) == 1 && at (14, 40) == 1
         && at (canvas.raster.width - 1, 40) == 0);
}
