/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/masks/resize.hpp"
#include "ui/masks/shape_tool.hpp"
#include <cmath>
#include <source_location>

using namespace dt;
using namespace dt::masks;

static void
_check (bool good, std::source_location at = std::source_location::current ())
{
  if (!good)
    g_error ("mask path baseline failed at %u", at.line ());
}

int
main ()
{
  cases::profile paths;
  const auto file = paths.home / "masks.ini";
  {
    settings_store settings (file);
    const auto defaults = resize_options::read (&settings);
    _check (!defaults.percent && defaults.step == 2
            && defaults.quality == path_quality{ 2048, true });
    save_resize_options (settings, { 5, true, { 512, false } });
    settings.save ();
  }
  settings_store settings (file);
  auto options = resize_options::read (&settings);
  _check (options.percent && options.step == 5
          && options.quality == path_quality{ 512, false });

  constexpr pixel_rect frame{ 0, 0, 800, 400 };
  stroke original{ { { { .25f, .25f }, .02f },
                     { { .5f, .25f }, .02f },
                     { { .5f, .5f }, .02f },
                     { { .25f, .5f }, .02f } },
                   true };
  work_queue jobs (1);
  path_resize resize;
  auto path = original;
  int count = 0;
  const auto step = [&] (double amount, bool relative = true)
    {
      resize.request (jobs, 1, path, frame, options, amount, relative,
                      [&] (const std::optional<stroke> &result)
                        {
                          ++count;
                          if (result)
                            path = *result;
                          return result.has_value ();
                        });
    };
  const auto wait = [&]
    {
      const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
      while (resize.busy () && g_get_monotonic_time () < deadline)
        {
          g_main_context_iteration (nullptr, false);
          g_usleep (1000);
        }
      _check (!resize.busy ());
    };
  step (options.step);
  step (options.step);
  wait ();
  _check (count == 1 && resize.amount (1, path, frame, false) == 20
          && resize.amount (1, path, frame, true) == 10);
  _check (resize.amount (2, path, frame, true) == 0);
  const auto large = path;
  step (-5);
  wait ();
  _check (resize.amount (1, path, frame, false) == 10);
  const auto small = path;
  step (10, false);
  wait ();
  _check (large == path);
  step (-90, false);
  wait ();
  _check (large == path && resize.amount (1, path, frame, false) == 20);
  options.quality = { 1024, true };
  step (5, false);
  wait ();
  _check (path != small && resize.amount (1, path, frame, false) == 10);
  const auto translate = [] (stroke s)
    {
      drawn_shape moved = std::move (s);
      move_shape (moved, .125f, -.125f);
      return std::get<stroke> (std::move (moved));
    };
  path = translate (path);
  _check (resize.amount (1, path, frame, false) == 10);
  step (0, false);
  wait ();
  _check (path == translate (original));
  step (-2);
  wait ();
  path.knots[0].radius *= 1.1f;
  _check (resize.amount (1, path, frame, true) == 0);
  const auto edited = path;
  step (10);
  resize.cancel ();
  jobs.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  _check (path == edited && !resize.busy () && count == 7);

  scale_path (original, 2);
  _check (original.knots.front ().point == mask_point{ .125f, .125f }
          && original.knots.front ().radius == .02f);
}
