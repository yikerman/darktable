/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawdenoise/panel.hpp"
#include "ops/rawdenoise/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <format>
#include <fstream>
#include <source_location>
#include <stdexcept>

using namespace dt;

namespace
{
void
_wait (auto ready,
       std::source_location caller = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (ready ())
        return;
      g_usleep (1000);
    }
  throw std::runtime_error (
      std::format ("timed out at line {}", caller.line ()));
}

void
_input (const std::string &command)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + command).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    throw std::runtime_error (command);
}
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.rawdenoise",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr)
      || !apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ())
    return 1;
  _input ("mousemove 1 1");
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.output / "chart.dng";
  cases::write_mosaic (path, false);
  const auto rgb = paths.output / "plain.ppm";
  std::ofstream (rgb, std::ios::binary) << "P6\n2 2\n255\nabcdefghijkl";
  const auto versions = import_photos (
      store, events,
      std::array{ prepare_import (path), prepare_import (rgb) });
  const auto version = versions[0];
  instance_id id{};
  ops::rawdenoise_settings kept;
  auto *host = open_window (app, "dt-rawdenoise");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("rawdenoise"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto &stack = editor.current ()->stack;
    const auto item = std::ranges::find_if (
        stack, [] (const instance &i)
          { return i.params.is<ops::rawdenoise_settings> (); });
    if (item == stack.end ())
      return 4;
    id = item->id;
    const auto settings = [&]
      {
        return find_instance (*editor.current (), id)
            ->params.as<ops::rawdenoise_settings> ();
      };
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *threshold = panels->control (id);
    auto *graph = gtk_widget_get_prev_sibling (threshold);
    if (!graph)
      return 5;
    const auto *graph_name = "raw denoise graph";
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (graph), GTK_ACCESSIBLE_PROPERTY_LABEL, graph_name);
    auto *track = bauhaus::track (threshold);
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (track),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "noise threshold");
    auto *spin = bauhaus::entry (threshold);
    auto *tabs = GTK_NOTEBOOK (gtk_widget_get_prev_sibling (graph));
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (tabs), GTK_ACCESSIBLE_PROPERTY_LABEL, "channel");
    if (gtk_notebook_get_n_pages (tabs) != 4
        || gtk_notebook_get_current_page (tabs) != 0
        || settings () != ops::rawdenoise_settings{}
        || bauhaus::visible_limits (threshold).digits != 3)
      return 6;
    gtk_notebook_set_current_page (tabs, 1);
    if (std::abs (gtk_spin_button_get_value (spin) - .01) > 1e-6
        || !gtk_widget_get_focusable (graph))
      return 6;
    gtk_spin_button_set_value (spin, .0625);
    const auto original = settings ();
    if (original.threshold != .0625)
      return 7;

    gtk_window_present (host);
    gtk_test_widget_wait_for_draw (graph);
    _input ("search --onlyvisible --name ^dt-rawdenoise$ windowfocus --sync");
    const auto move = [&] (int x, int y)
      {
        graphene_point_t from{ float (x), float (y) }, to{};
        if (!gtk_widget_compute_point (graph, GTK_WIDGET (host), &from, &to))
          throw std::runtime_error ("graph is outside the window");
        const int scale = gtk_widget_get_scale_factor (graph);
        _input (std::format ("search --onlyvisible --name ^dt-rawdenoise$ "
                             "mousemove --window %@ {} {}",
                             std::lround (to.x * scale),
                             std::lround (to.y * scale)));
      };
    auto *scroll = GTK_SCROLLED_WINDOW (
        gtk_widget_get_ancestor (graph, GTK_TYPE_SCROLLED_WINDOW));
    auto *adjustment = gtk_scrolled_window_get_vadjustment (scroll);
    graphene_rect_t bounds;
    if (!gtk_widget_compute_bounds (graph, GTK_WIDGET (scroll), &bounds))
      return 8;
    gtk_adjustment_set_value (adjustment, gtk_adjustment_get_value (adjustment)
                                              + bounds.origin.y - 60);
    gtk_test_widget_wait_for_draw (graph);
    const auto width = gtk_widget_get_width (graph);
    move (width / 2, 95);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    if (!gtk_widget_has_focus (graph))
      return 8;
    move (width / 2, 143);
    _wait ([&] { return settings ().bands[1][2] < .3f; });
    move (width / 2, 120);
    _wait ([&] { return settings ().bands[1][2] > .3f; });
    _input ("mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    const auto adjusted = settings ();
    if (adjusted.bands[0] != original.bands[0]
        || adjusted.bands[2] != original.bands[2]
        || adjusted.bands[3] != original.bands[3])
      return 9;
    room.history (false);
    if (settings ().bands[1] != original.bands[1]
        || settings ().threshold != .0625)
      return 9;
    room.history (true);
    if (settings ().bands[1] != adjusted.bands[1])
      return 10;

    move (width / 2, 95);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    move (width / 2, 145);
    _wait ([&] { return settings ().bands[1] != adjusted.bands[1]; });
    _input ("key Escape mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    if (settings ().bands[1] != adjusted.bands[1])
      return 11;

    _input ("click --repeat 2 --delay 90 1");
    _wait ([&] { return settings ().bands[1] == original.bands[1]; });
    if (settings ().threshold != .0625
        || gtk_spin_button_get_value (spin) != .0625)
      return 12;
    save_preset (store, "check",
                 { adjusted, { "threshold", "all", "red", "green", "blue" } });
    if (!panels->preset (id, "check") || settings () != adjusted
        || !panels->reset (id) || settings () != ops::rawdenoise_settings{})
      return 13;
    room.history (false);
    kept = settings ();
    if (kept != adjusted || !room.save ())
      return 14;
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *editor.current ();
          });
    gtk_notebook_set_current_page (tabs, 3);
    move (width / 2, 80);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    move (width / 2, 120);
    _wait ([&] { return settings ().bands[3] != kept.bands[3]; });
    auto late = gtk::hold (tabs);
    auto held = gtk::hold (graph);
    if (!room.open (versions[1]))
      return 15;
    _input ("mouseup 1");
    _wait ([&] { return !room.busy (); });
    gtk_notebook_set_current_page (late.get (), 2);
    if (room.current ()->document.editor.current ()->input.kind
            != input_kind::rgb
        || room.add_operation ("rawdenoise"))
      return 16;
  }
  {
    darkroom reopened (app, store, events, workers, host);
    if (!reopened.open (version))
      return 17;
    _wait ([&] { return !reopened.busy (); });
    const auto *item
        = find_instance (*reopened.current ()->document.editor.current (), id);
    if (!item || item->params.as<ops::rawdenoise_settings> () != kept
        || !reopened.panels ()->focus (id))
      return 18;
    auto notice = gtk::hold (ops::rawdenoise_unavailable ());
    if (std::string_view (gtk_label_get_text (GTK_LABEL (notice.get ())))
        != "raw denoising\nonly works for raw images.")
      return 19;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
