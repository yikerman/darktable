/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rgblevels/settings.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <format>
#include <semaphore>
#include <source_location>

using namespace dt;
using namespace dt::ops;
using cases::check;

static void
_run (GtkApplication *app, const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto photo = import_source (store, events, file);
  constexpr instance_id target{ 1 }, exposure{ 2 };
  rgblevels_settings p{ .mode = levels_mode::independent };
  {
    auto doc = document_session::open (store, photo);
    auto root = *doc.editor.current ();
    root.working = DT_COLORSPACE_LIN_REC709;
    root.stack = { { exposure, exposure_settings{} }, { target, p, false } };
    doc.editor.apply (cases::valid (root));
    check (doc.save (store, events));
  }

  darkroom room (app, store, events, workers);
  gtk_window_set_title (room.window (), "dt-levels");
  const auto finish = [&]
    {
      while (room.busy ())
        g_main_context_iteration (nullptr, true);
      check (room.error ().empty ());
    };
  check (room.open (photo));
  finish ();
  check (room.panels ()->focus (target));
  auto *canvas = room.canvas ();
  gtk_test_widget_wait_for_draw (canvas);
  finish ();
  auto *tabs = GTK_NOTEBOOK (
      gtk_widget_get_next_sibling (room.panels ()->control (target)));
  auto *graph = gtk_widget_get_next_sibling (GTK_WIDGET (tabs));
  auto *points = gtk_widget_get_next_sibling (graph);
  auto *automatic = gtk_widget_get_next_sibling (points);
  auto *region = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (automatic));
  const auto armed = [&]
    {
      const bool active = gtk_toggle_button_get_active (region);
      check (active != canvas_free (canvas));
      return active;
    };
  const auto image = room.current ();
  auto &editor = image->document.editor;
  const auto settings = [&]
    { return present (find_instance (*editor.current (), target)).params; };
  const auto move = [&] (double x, double y)
    {
      const auto at = canvas_mapping (canvas)->forward ({ x, y });
      const graphene_point_t from{ float (at.x), float (at.y) };
      graphene_point_t to{};
      check (gtk_widget_compute_point (canvas, GTK_WIDGET (room.window ()),
                                       &from, &to));
      const auto scale = gtk_widget_get_scale_factor (canvas);
      return std::format ("mousemove --window %1 {} {} ", int (to.x * scale),
                          int (to.y * scale));
    };
  const auto send = [&] (const std::string &input)
    {
      const std::string cmd
          = "xdotool search --onlyvisible --name ^dt-levels$ "
            "windowraise windowfocus --sync "
            + input;
      int status;
      check (g_spawn_command_line_sync (cmd.c_str (), nullptr, nullptr,
                                        &status, nullptr)
             && status == 0);
      gtk_test_widget_wait_for_draw (canvas);
    };
  const auto drag = [&] (double x)
    { send (move (x, 0) + "mousedown 1 " + move (x + 2, 2) + "mouseup 1"); };

  const auto initial = editor.current ();
  gtk_toggle_button_set_active (region, true);
  check (armed () && editor.current () == initial);
  // the first two rows of cases::chart have red [0, .125] in columns
  // [1, 3) and [-.125, .5] in [2, 4). the latter clips to [0, .5]
  drag (1);
  finish ();
  p.levels[0] = { 0, .0625f, .125f };
  check (settings () == p && armed ());
  const auto first = editor.current ();
  drag (2);
  finish ();
  p.levels[0] = { 0, .25f, .5f };
  check (settings () == p && armed ());
  const auto second = editor.current ();
  room.history (false);
  finish ();
  check (editor.current () == first && armed ());
  room.history (true);
  finish ();
  check (editor.current () == second && armed ());

  // leave a real measurement queued while its recipient changes
  std::binary_semaphore entered (0), release (0);
  const auto hold
      = [&] (std::source_location site = std::source_location::current ())
    {
      (void)workers.submit (
          [&] (std::stop_token)
            {
              entered.release ();
              release.acquire ();
              return 0;
            });
      entered.acquire ();
      drag (1);
      check (armed () && room.busy (), site);
    };
  hold ();
  gtk_notebook_set_current_page (tabs, 1);
  gtk_notebook_set_current_page (tabs, 0);
  release.release ();
  finish ();
  check (editor.current () == second && armed ());

  hold ();
  room.history (false);
  room.history (true);
  release.release ();
  finish ();
  check (editor.current () == second && armed ());

  send (move (1, 0) + "mousedown 1 " + move (3, 2) + "key Escape mouseup 1");
  finish ();
  check (editor.current () == second && armed ());
  send (move (1, 1) + "click 3");
  check (editor.current () == second && !armed ());

  // handing off to whole auto or a point picker releases the region
  gtk_toggle_button_set_active (region, true);
  g_signal_emit_by_name (gtk_widget_get_first_child (automatic), "clicked");
  finish ();
  check (!armed ()
         && settings ()
                == rgblevels_settings{ .mode = levels_mode::independent });
  room.history (false);
  finish ();
  check (editor.current () == second);
  gtk_toggle_button_set_active (region, true);
  auto *gray
      = gtk_widget_get_next_sibling (gtk_widget_get_first_child (points));
  g_signal_emit_by_name (gray, "clicked");
  finish ();
  check (!gtk_toggle_button_get_active (region) && !canvas_free (canvas));
  send (move (.5, .5) + "click 1");
  finish ();
  p.levels[0][1] = .3125f;
  check (settings () == p && !canvas_free (canvas));
  room.history (false);
  finish ();
  room.history (false);
  finish ();
  check (editor.current () == second && !armed ());

  gtk_toggle_button_set_active (region, true);
  check (room.panels ()->focus (exposure));
  check (!armed ());
  check (room.panels ()->focus (target));
  finish ();
  gtk_toggle_button_set_active (region, true);
  hold ();
  check (room.open (photo));
  release.release ();
  finish ();
  check (room.current () != image);
  check (*room.current ()->document.editor.current () == *second);
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.region",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _run (app, paths);
  g_object_unref (app);
}
