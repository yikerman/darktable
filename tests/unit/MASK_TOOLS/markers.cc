/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"

#include <cmath>
#include <format>
#include <source_location>

using namespace dt;

static void
check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("mask markers failed at %u", at.line ());
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  std::vector<double> values{ 0, 0, 1, 1 };
  int edits = 0;
  auto *range
      = bauhaus::range ("input", { 0, 1, .001, 0, 3 }, values, values,
                        [&] (drag_phase phase, const auto &v)
                          {
                            if (phase == drag_phase::end)
                              {
                                values = v;
                                ++edits;
                              }
                          },
                        { { 0, { 0, 0, 0, 1 } }, { 1, { .75, 0, 0, 1 } } });
  auto *track = bauhaus::track (range);
  gtk_widget_set_size_request (track, 320, 28);
  gtk_widget_add_css_class (track, "mask-range");
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-mask-markers");
  gtk_window_set_child (window, range);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (track);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (track, GTK_WIDGET (window), &bounds));
  auto scale = gtk_widget_get_scale_factor (track);
  auto at = [&] (double u, bool top)
    {
      return std::format (
          " mousemove --window %1 {} {} ",
          std::lround (scale * (bounds.origin.x + u * bounds.size.width)),
          std::lround (
              scale
              * (bounds.origin.y + (top ? .2 : .8) * bounds.size.height)));
    };
  auto drag = [&] (bool top, double x, double target, int i)
    {
      const auto before = values;
      const int old = edits;
      int status;
      auto cmd = "xdotool search --onlyvisible --name ^dt-mask-markers$"
                 + at (x, top) + "mousedown 1" + at (target, top)
                 + "mouseup 1";
      check (g_spawn_command_line_sync (cmd.c_str (), nullptr, nullptr,
                                        &status, nullptr)
             && !status);
      const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
      while (edits == old && g_get_monotonic_time () < end)
        {
          while (g_main_context_iteration (nullptr, false))
            {
            }
          g_usleep (1000);
        }
      check (edits == old + 1);
      for (int j = 0; j < 4; ++j)
        check (i == j ? std::abs (values[j] - target) < .03
                      : values[j] == before[j]);
    };
  drag (true, .02, .35, 1);
  drag (false, .02, .18, 0);
  gtk_widget_add_css_class (track, "mask-reversed");
  drag (false, .98, .72, 2);
  drag (true, .98, .86, 3);
  gtk_window_destroy (window);
}
