/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/tonecurve/settings.h"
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
  auto *app = gtk_application_new ("org.darktable.test.tonecurve",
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
  auto *host = open_window (app, "dt-tonecurve");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("tonecurve"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    const auto settings = [&]
      {
        return find_instance (*editor.current (), id)
            ->params.as<ops::tonecurve_settings> ();
      };
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *space = panels->control (id);
    auto *row = gtk_widget_get_next_sibling (space);
    auto *tabs = gtk_widget_get_first_child (row);
    auto *a = gtk_widget_get_next_sibling (gtk_widget_get_first_child (tabs));
    auto *graph = gtk_widget_get_next_sibling (row);
    auto *method = gtk_widget_get_next_sibling (graph);
    auto *preserve = gtk_widget_get_next_sibling (method);
    auto *scale = gtk_widget_get_next_sibling (preserve);
    if (gtk_widget_get_visible (tabs) || !gtk_widget_get_visible (preserve)
        || gtk_drop_down_get_selected (GTK_DROP_DOWN (space)) != 3
        || gtk_drop_down_get_selected (GTK_DROP_DOWN (preserve)) != 3
        || gtk_drop_down_get_selected (GTK_DROP_DOWN (method)) != 2)
      return 5;
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (graph), GTK_ACCESSIBLE_PROPERTY_LABEL, "curve");
    gtk_drop_down_set_selected (GTK_DROP_DOWN (space), 1);
    if (settings ().space != ops::tone_space::independent
        || !gtk_widget_get_visible (tabs) || gtk_widget_get_visible (preserve))
      return 6;
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (a), true);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (method), 1);
    for (auto kind : settings ().methods)
      if (kind != interpolation::catmull_rom)
        return 7;
    const auto original = settings ();
    gtk_window_present (host);
    gtk_test_widget_wait_for_draw (graph);
    _input ("search --onlyvisible --name ^dt-tonecurve$ windowfocus --sync");
    const auto move = [&] (int x, int y)
      {
        graphene_point_t from{ float (x), float (y) }, to{};
        if (!gtk_widget_compute_point (graph, GTK_WIDGET (host), &from, &to))
          throw std::runtime_error ("graph is outside the window");
        const int scale = gtk_widget_get_scale_factor (graph);
        _input (std::format ("search --onlyvisible --name ^dt-tonecurve$ "
                             "mousemove --window %@ {} {}",
                             std::lround (to.x * scale),
                             std::lround (to.y * scale)));
      };

    auto *picker = gtk_widget_get_last_child (row);
    auto *scope = GTK_DROP_DOWN (gtk_widget_get_first_child (room.scopes ()));
    const auto before_pick = gtk_drop_down_get_selected (scope);
    gtk_widget_activate (picker);
    _wait (
        [&]
          {
            return gtk_widget_get_state_flags (picker)
                   & GTK_STATE_FLAG_CHECKED;
          });
    if (gtk_drop_down_get_selected (scope) != before_pick
        || !room.key (GDK_KEY_Escape, {}))
      return 18;
    gtk_test_widget_wait_for_draw (graph);
    const auto width = gtk_widget_get_width (graph);
    const auto height = gtk_widget_get_height (graph);
    move (width / 2, height / 2);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    move (width / 2, height / 2 - std::lround ((height - 2) * .05));
    _wait ([&] { return settings ().curves[1][1].y > .54; });
    _input ("mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    const auto adjusted = settings ();
    if (adjusted.curves[0] != original.curves[0]
        || adjusted.curves[2] != original.curves[2]
        || std::abs (adjusted.curves[1][1].y - .55) > .004
        || !gtk_widget_has_focus (graph))
      return 8;
    room.history (false);
    if (settings ().curves != original.curves)
      return 9;
    room.history (true);
    if (settings ().curves != adjusted.curves)
      return 10;
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    move (width / 2, height * 2 / 3);
    _wait ([&] { return settings ().curves != adjusted.curves; });
    _input ("key Escape mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    if (settings ().curves != adjusted.curves)
      return 11;
    _input ("click --repeat 2 --delay 90 1");
    _wait ([&] { return settings ().curves == original.curves; });
    if (settings ().methods[1] != interpolation::monotone_hermite
        || settings ().methods[0] != interpolation::catmull_rom)
      return 12;
    move (width / 4, height / 3);
    _input ("keydown ctrl click 1 keyup ctrl");
    _wait ([&] { return settings ().curves[1].size () == 4; });
    const auto point = settings ().curves[1][1];
    if (std::abs (point.x - point.y) > 1e-6)
      return 17;
    move (width / 4, height * 3 / 4);
    _input ("key Up");
    _wait (
        [&]
          {
            return std::abs (settings ().curves[1][1].y - point.y - .001)
                   < 1e-6;
          });
    _input ("click 5");
    _wait (
        [&]
          { return std::abs (settings ().curves[1][1].y - point.y) < 1e-6; });
    _input ("click 3");
    _wait ([&] { return settings ().curves == original.curves; });
    const auto before = editor.current ();
    gtk_spin_button_set_value (bauhaus::entry (scale), 14);
    if (*editor.current () != *before || !panels->reset (id)
        || settings ().space != ops::tone_space::rgb
        || gtk_spin_button_get_value (bauhaus::entry (scale)) != 0)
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
            && std::string_view (label) == "gamma 2.0")
          break;
        ++selected;
      }
    if (selected == guint (g_menu_model_get_n_items (model))
        || !gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", selected)
        || settings ().curves[0][3].y != .25
        || settings ().preserve_colors != 0)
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
    const auto &kept = item.params.as<ops::tonecurve_settings> ();
    if (kept.curves[0][3].y != .25 || kept.preserve_colors != 0
        || !reopened.panels ()->focus (item.id))
      return 16;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
