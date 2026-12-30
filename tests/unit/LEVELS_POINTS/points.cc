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
#include <limits>
#include <semaphore>

using namespace dt;
using namespace dt::ops;
using cases::check;

static void
_run (GtkApplication *app, const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto chart = paths.output / "chart.tif";
  const auto other = paths.output / "flipped.tif";
  cases::write_chart (chart);
  cases::write_chart (other, ORIENTATION_TOPRIGHT);
  const auto photo = import_source (store, events, chart);
  const auto next = import_source (store, events, other);
  check (photo != next);
  constexpr instance_id target{ 1 }, exposure{ 2 };
  rgblevels_settings p{ .mode = levels_mode::independent };
  for (auto version : { photo, next })
    {
      auto doc = document_session::open (store, version);
      auto root = *doc.editor.current ();
      root.working = DT_COLORSPACE_LIN_REC709;
      root.stack = { { exposure, exposure_settings{} }, { target, p, false } };
      doc.editor.apply (cases::valid (root));
      check (doc.save (store, events));
    }

  darkroom room (app, store, events, workers);
  gtk_window_set_title (room.window (), "dt-levels-points");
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
  auto *black = gtk_widget_get_first_child (points);
  auto *gray = gtk_widget_get_next_sibling (black);
  auto *white = gtk_widget_get_next_sibling (gray);
  auto *automatic = gtk_widget_get_next_sibling (points);
  auto *whole = gtk_widget_get_first_child (automatic);
  auto *region = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (automatic));
  const auto image = room.current ();
  auto &editor = image->document.editor;
  const auto current
      = [&] { return present (find_instance (*editor.current (), target)); };
  const auto press
      = [] (auto *button) { g_signal_emit_by_name (button, "clicked"); };
  const auto checked = [] (auto *button)
    {
      return bool (gtk_widget_get_state_flags (button)
                   & GTK_STATE_FLAG_CHECKED);
    };
  const auto move = [&] (double x, double y)
    {
      const auto at = present (canvas_mapping (canvas)).forward ({ x, y });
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
          = "xdotool search --onlyvisible --name ^dt-levels-points$ "
            "windowraise windowfocus --sync "
            + input;
      int status;
      check (g_spawn_command_line_sync (cmd.c_str (), nullptr, nullptr,
                                        &status, nullptr)
             && status == 0);
      gtk_test_widget_wait_for_draw (canvas);
    };
  const auto pick
      = [&] (double x, double y) { send (move (x, y) + "click 1"); };

  std::binary_semaphore entered (0), release (0);
  const auto gate = [&]
    {
      check (bool (workers.submit (
          [&] (std::stop_token)
            {
              entered.release ();
              release.acquire ();
            })));
    };
  const auto hold = [&]
    {
      gate ();
      entered.acquire ();
    };

  const auto original = editor.current ();
  hold ();
  press (gray);
  check (checked (gray) && !canvas_free (canvas) && room.busy ()
         && !current ().enabled);
  press (gray);
  release.release ();
  finish ();
  check (!checked (gray) && canvas_free (canvas)
         && editor.current () == original);
  press (black);
  finish ();
  check (checked (black) && editor.current () == original);
  send (move (1.5, .5) + "key Escape");
  check (!checked (black) && canvas_free (canvas) && !current ().enabled);

  // center and red at (0,0), (1,0), and (4,1) in the TIFF chart
  press (gray);
  finish ();
  p.levels[0][1] = 0.f;
  check (checked (gray) && current ().params == p && current ().enabled);

  // let a point edit publish before its replacement preview can render
  const auto center = editor.current ();
  const auto view = room.view ();
  const auto displayed = view->accepted ();
  check (displayed && displayed->request->closure.root == center);
  hold ();
  pick (.5, .5);
  gate ();
  release.release ();
  entered.acquire ();
  while (editor.current () == center)
    g_main_context_iteration (nullptr, true);
  p.levels[0][1] = .3125f;
  check (checked (gray) && current ().params == p);
  const auto first = editor.current ();
  check (view->accepted () == displayed && !view->current (displayed->id));
  send (move (3.5, .5) + "mousedown 1");
  release.release ();
  finish ();
  check (view->accepted ()->request->closure.root == first);
  send ("mouseup 1");
  finish ();
  check (checked (gray) && editor.current () == first);

  pick (1.5, .5);
  finish ();
  p.levels[0][1] = .125f;
  const auto second = editor.current ();
  check (checked (gray) && current ().params == p);
  send (move (.5, 2.5) + "mousedown 1 " + move (4.5, 1.5) + "mouseup 1");
  finish ();
  p.levels[0][1] = .375f;
  const auto third = editor.current ();
  check (checked (gray) && current ().params == p);
  room.history (false);
  finish ();
  check (!checked (gray) && canvas_free (canvas)
         && editor.current () == second);
  room.history (true);
  finish ();
  check (editor.current () == third);

  press (gray);
  finish ();
  check (checked (gray) && editor.current () == third);
  hold ();
  pick (.5, .5);
  check (room.busy ());
  room.history (false);
  room.history (true);
  release.release ();
  finish ();
  check (!checked (gray) && canvas_free (canvas)
         && editor.current () == third);

  press (gray);
  finish ();
  p.levels[0][1] = .3125f;
  check (checked (gray) && current ().params == p);
  const auto before_channel = editor.current ();
  hold ();
  pick (1.5, .5);
  check (room.busy ());
  gtk_notebook_set_current_page (tabs, 1);
  release.release ();
  finish ();
  check (!checked (gray) && canvas_free (canvas)
         && editor.current () == before_channel);

  press (black);
  finish ();
  pick (.5, 2.5);
  finish ();
  p.levels[1][0] = .0625f;
  check (checked (black) && current ().params == p);
  press (white);
  finish ();
  p.levels[1][2] = .5f + std::numeric_limits<float>::epsilon ();
  check (!checked (black) && checked (white) && current ().params == p);
  gtk_toggle_button_set_active (region, true);
  check (!checked (white) && gtk_toggle_button_get_active (region)
         && !canvas_free (canvas));
  press (whole);
  finish ();
  p.levels[1] = default_levels;
  check (!gtk_toggle_button_get_active (region) && canvas_free (canvas)
         && current ().params == p);

  press (gray);
  finish ();
  check (checked (gray) && room.panels ()->focus (exposure));
  check (!checked (gray) && canvas_free (canvas));
  check (room.panels ()->focus (target));
  press (gray);
  finish ();
  const auto visible = editor.current ();
  hold ();
  pick (1.5, .5);
  check (room.busy ());
  gtk_widget_set_visible (points, false);
  release.release ();
  finish ();
  check (!checked (gray) && canvas_free (canvas)
         && editor.current () == visible);
  gtk_widget_set_visible (points, true);

  press (gray);
  finish ();
  const auto saved = editor.current ();
  hold ();
  pick (3.5, .5);
  check (room.busy ());
  check (room.open (next));
  release.release ();
  finish ();
  check (room.current () != image && canvas_free (canvas));
  check (!present (find_instance (*room.current ()->document.editor.current (),
                                  target))
              .enabled);
  check (room.open (photo));
  finish ();
  check (canvas_free (canvas)
         && *room.current ()->document.editor.current () == *saved);
  check (*document_session::open (store, photo).editor.current () == *saved);
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.levels.points",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _run (app, paths);
  g_object_unref (app);
}
