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
using namespace dt::masks;

static void
check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "path failed at %u\n", at.line ());
      std::abort ();
    }
}

int
main (int argc, char **argv)
{
  cases::profile profile;
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "opencl"
                          ? backend::opencl
                          : backend::vulkan;
  const pixel_rect frame{ 0, 0, 256, 180 };
  auto polygon = [&] (std::initializer_list<pixel_point> points)
    {
      stroke path{ {}, true };
      for (auto p : points)
        path.knots.push_back (
            { { float (p.x / frame.width), float (p.y / frame.height) },
              .05f });
      return path;
    };
  const auto box
      = polygon ({ { 25, 30 }, { 120, 30 }, { 120, 150 }, { 25, 150 } });
  auto image = image_buffer::allocate (
      frame, { color_model::none, channel_role::coverage });
  const trace_grid grid{ frame, 0, 0, 1, frame };
  for (int y = 0; y < frame.height; y++)
    for (int x = 0; x < frame.width; x++)
      image (x, y) = (x >= 25 && x < 120 && y >= 30 && y < 150)
                     || std::hypot (x + .5 - 191, y + .5 - 90) < 42;
  auto contains = [&] (stroke s, double x, double y)
    {
      for (auto &k : s.knots)
        k.radius = 0;
      return shape_covers (
          s, frame, { float (x / frame.width), float (y / frame.height) });
    };
  // for a split outline, smooth and sharp yield different node counts
  for (bool smooth : { true, false })
    {
      const auto split = trace_path (image, grid, box, 0, smooth);
      check (split && valid_shape (*split));
      check (contains (*split, 80, 85) == smooth
             && contains (*split, 190, 80) != smooth);
    }
  for (int y = 0; y < frame.height; y++)
    for (int x = 0; x < frame.width; x++)
      image (x, y) = x >= 25 && x < 120 && y >= 30 && y < 150
                     && std::hypot (x + .5 - 70, y + .5 - 90) > 30;
  auto ring = trace_path (image, grid, box, 0, false);
  check (ring && contains (*ring, 33, 90) && contains (*ring, 70, 90));
  const auto notch = polygon ({ { 25, 30 },
                                { 105, 30 },
                                { 105, 125 },
                                { 165, 125 },
                                { 165, 30 },
                                { 230, 30 },
                                { 230, 150 },
                                { 25, 150 } });
  const auto neck = polygon ({ { 20, 20 },
                               { 95, 20 },
                               { 95, 88 },
                               { 165, 88 },
                               { 165, 20 },
                               { 230, 20 },
                               { 230, 160 },
                               { 165, 160 },
                               { 165, 92 },
                               { 95, 92 },
                               { 95, 160 },
                               { 20, 160 } });
  for (int res : { 512, 1024, 2048 })
    for (bool smooth : { false, true })
      {
        const path_quality q{ res, smooth };
        check (resize_path (box, frame, 0, q, target) == box);
        check (!resize_path (box, frame, -50, q, target));
        const auto grow = resize_path (box, frame, 8, q, target);
        const auto inset = resize_path (box, frame, -8, q, target);
        check (grow && inset && valid_shape (*grow) && valid_shape (*inset));
        check (contains (*grow, 18, 90) && !contains (*grow, 15, 90));
        check (contains (*inset, 35, 90) && !contains (*inset, 30, 90));
        for (const auto &k : inset->knots)
          check (k.in && k.out && std::abs (k.radius - .05f) < 1e-5f);
        const auto valley = resize_path (notch, frame, 5, q, target);
        check (valley && contains (*valley, 108, 70)
               && !contains (*valley, 135, 70));
        const auto small = resize_path (neck, frame, -4, q, target);
        check (small
               && contains (*small, 60, 60) != contains (*small, 190, 60));
        const auto large = resize_path (neck, frame, 4, q, target);
        check (large && contains (*large, 60, 60) && contains (*large, 190, 60)
               && contains (*large, 120, 90));
      }
}
