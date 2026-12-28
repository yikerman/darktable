/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "runtime/object_refine.h"

#include <cmath>
#include <format>

namespace
{
using namespace dt;

// dt_dense_crf_binary, 568e41788a src/common/densecrf.cc:102
void
_check (int w, int h, int mid, bool edge, int iterations, float left,
        float right)
{
  const pixel_rect area{ 7, 11, w, h };
  auto guide = sample_buffer<std::uint8_t>::allocate (
      area, { color_model::rgb, channel_role::padding });
  auto prior = image_buffer::allocate (
      area, { color_model::none, channel_role::coverage });
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      {
        prior (area.x + x, area.y + y) = x < mid - 1    ? .65f
                                         : x == mid - 1 ? .51f
                                         : x == mid     ? .49f
                                                        : .35f;
        for (int c = 0; c < 4; ++c)
          guide (area.x + x, area.y + y, c)
              = std::uint8_t (edge ? (x < mid ? 50 : 180) + 3 * c : 50);
      }
  const auto result
      = masks::refine_boundary (prior, guide, { .iterations = iterations });
  auto a = result (area.x + mid - 1, area.y + h / 2),
       b = result (area.x + mid, area.y + h / 2);
  if (std::abs (a - left) > 3.e-5f || std::abs (b - right) > 3.e-5f)
    throw std::runtime_error (
        std::format ("object boundary {}x{}, got {}, {}, expected {}, {}", w,
                     h, a, b, left, right));
  std::stop_source stop;
  stop.request_stop ();
  try
    {
      masks::refine_boundary (prior, guide, {}, stop.get_token ());
      throw std::runtime_error ("ignored boundary cancellation");
    }
  catch (const job_canceled &)
    {
    }
}
}

int
main ()
{
  _check (32, 17, 16, false, 1, .56819081f, .41791320f);
  _check (32, 17, 16, true, 1, .94063032f, .06165743f);
  _check (32, 17, 16, false, 3, .69677651f, .26787663f);
  _check (32, 17, 16, true, 3, .99996591f, .00003487f);
  _check (521, 7, 512, false, 3, .96551949f, .85444850f);
  _check (521, 7, 512, true, 1, .93697917f, .06681243f);
}
