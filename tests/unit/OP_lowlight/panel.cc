/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lowlight/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <format>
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
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  auto *app = gtk_application_new ("org.darktable.test.lowlight",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr)
      || !apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ())
    return 1;
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.output / "chart.tif";
  cases::write_chart (path);
  const auto version = import_source (store, events, path);
  auto *host = open_window (app, "dt-lowlight");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("lowlight"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    const auto settings = [&]
      {
        return find_instance (*editor.current (), id)
            ->params.as<ops::lowlight_settings> ();
      };
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *blue = panels->control (id);
    auto *graph = gtk_widget_get_prev_sibling (blue);
    if (!graph)
      return 5;
    const auto *graph_name = "day and night vision transition graph";
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (graph), GTK_ACCESSIBLE_PROPERTY_LABEL, graph_name);
    auto *track = bauhaus::track (blue);
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (track), GTK_ACCESSIBLE_PROPERTY_LABEL, "blue shift");
    auto *spin = bauhaus::entry (blue);
    if (gtk_spin_button_get_value (spin) != 0
        || !gtk_widget_get_focusable (graph))
      return 6;
    gtk_spin_button_set_value (spin, 38);
    const auto original = settings ();
    if (original.blueness != 38)
      return 7;

    gtk_window_present (host);
    gtk_test_widget_wait_for_draw (graph);
    _input ("search --onlyvisible --name ^dt-lowlight$ windowfocus --sync");
    const auto move = [&] (int x, int y)
      {
        graphene_point_t from{ float (x), float (y) }, to{};
        if (!gtk_widget_compute_point (graph, GTK_WIDGET (host), &from, &to))
          throw std::runtime_error ("graph is outside the window");
        const int scale = gtk_widget_get_scale_factor (graph);
        _input (std::format ("search --onlyvisible --name ^dt-lowlight$ "
                             "mousemove --window %@ {} {}",
                             std::lround (to.x * scale),
                             std::lround (to.y * scale)));
      };
    const auto width = gtk_widget_get_width (graph);
    move (width * 2 / 5, 95);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    if (!gtk_widget_has_focus (graph))
      return 8;
    move (width * 2 / 5, 143);
    _wait ([&] { return settings ().transition_y[2] < .3f; });
    move (width * 2 / 5, 120);
    _wait ([&] { return settings ().transition_y[2] > .3f; });
    _input ("mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    const auto adjusted = settings ();
    room.history (false);
    if (settings ().transition_y != original.transition_y
        || settings ().blueness != 38)
      return 9;
    room.history (true);
    if (settings ().transition_y != adjusted.transition_y)
      return 10;

    move (width * 2 / 5, 95);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    move (width * 2 / 5, 145);
    _wait ([&] { return settings ().transition_y != adjusted.transition_y; });
    _input ("key Escape mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    if (settings ().transition_y != adjusted.transition_y)
      return 11;

    _input ("click --repeat 2 --delay 90 1");
    _wait ([&] { return settings ().transition_y == original.transition_y; });
    if (settings ().blueness != 38 || gtk_spin_button_get_value (spin) != 38)
      return 12;
    if (!panels->reset (id) || settings ().blueness != 0
        || gtk_spin_button_get_value (spin) != 0)
      return 13;
    // GTK X11 can submit the tooltip frame again when the popover opens
    _input ("mousemove 20 20");
    gtk_test_widget_wait_for_draw (graph);
    auto *menu = panels->menu (id);
    _wait ([&] { return !panels->loading_recipe (); });
    auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (menu));
    guint selected = 0;
    while (selected < guint (g_menu_model_get_n_items (model)))
      {
        g_autofree char *label = nullptr;
        if (g_menu_model_get_item_attribute (
                model, selected, G_MENU_ATTRIBUTE_LABEL, "s", &label)
            && std::string_view (label) == "night street dark")
          break;
        ++selected;
      }
    if (selected == guint (g_menu_model_get_n_items (model))
        || !gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", selected)
        || settings ().transition_x[1] != .15f || settings ().blueness != 40
        || gtk_spin_button_get_value (spin) != 40)
      return 14;
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });
  }
  {
    darkroom reopened (app, store, events, workers, host);
    if (!reopened.open (version))
      return 15;
    _wait ([&] { return !reopened.busy (); });
    const auto &item
        = reopened.current ()->document.editor.current ()->stack.back ();
    const auto &kept = item.params.as<ops::lowlight_settings> ();
    if (kept.transition_x[1] != .15f || kept.blueness != 40
        || !reopened.panels ()->focus (item.id)
        || gtk_spin_button_get_value (
               bauhaus::entry (reopened.panels ()->control (item.id)))
               != 40)
      return 16;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
