/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/basecurve/settings.h"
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
  auto *app = gtk_application_new ("org.darktable.test.basecurve",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr)
      || !apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ())
    return 1;
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.output / "chart.tif";
  cases::write_chart (path);
  const auto version = import_source (store, events, path);
  auto *host = open_window (app, "dt-basecurve");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("basecurve"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    const auto settings = [&]
      {
        return find_instance (*editor.current (), id)
            ->params.as<ops::basecurve_settings> ();
      };
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;

    auto *preserve = panels->control (id);
    auto *square = gtk_widget_get_prev_sibling (preserve);
    auto *graph = gtk_aspect_frame_get_child (GTK_ASPECT_FRAME (square));
    auto *fusion = gtk_widget_get_next_sibling (preserve);
    auto *shift = gtk_widget_get_next_sibling (fusion);
    auto *bias = gtk_widget_get_next_sibling (shift);
    auto *scale = gtk_widget_get_next_sibling (bias);
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (graph), GTK_ACCESSIBLE_PROPERTY_LABEL, "curve");
    const auto original = settings ();
    if (original.points.size () != 6 || original.exposure_fusion
        || gtk_widget_get_visible (shift) || gtk_widget_get_visible (bias)
        || gtk_drop_down_get_selected (GTK_DROP_DOWN (preserve)) != 1)
      return 5;
    for (int i = 0; i < 7; ++i)
      {
        gtk_drop_down_set_selected (GTK_DROP_DOWN (preserve), i);
        if (settings ().preserve_colors != i)
          return 6;
      }
    for (int i : { 1, 2 })
      {
        gtk_drop_down_set_selected (GTK_DROP_DOWN (fusion), i);
        if (settings ().exposure_fusion != i || !gtk_widget_get_visible (shift)
            || !gtk_widget_get_visible (bias))
          return 7;
      }
    gtk_spin_button_set_value (bauhaus::entry (shift), 2.25);
    bauhaus::reset (bias);
    if (settings ().exposure_bias != 0 || settings ().exposure_stops != 2.25f)
      return 8;
    room.history (false);
    if (settings ().exposure_bias != 1)
      return 9;
    room.history (true);
    const auto before = editor.current ();
    gtk_spin_button_set_value (bauhaus::entry (scale), 3);
    if (*editor.current () != *before)
      return 10;
    gtk_window_present (host);
    gtk_test_widget_wait_for_draw (graph);
    _input ("search --onlyvisible --name ^dt-basecurve$ windowfocus --sync");
    const auto move = [&] (int x, int y)
      {
        graphene_point_t from{ float (x), float (y) }, to{};
        if (!gtk_widget_compute_point (graph, GTK_WIDGET (host), &from, &to))
          throw std::runtime_error ("graph is outside the window");
        const int scale = gtk_widget_get_scale_factor (graph);
        _input (std::format ("search --onlyvisible --name ^dt-basecurve$ "
                             "mousemove --window %@ {} {}",
                             std::lround (to.x * scale),
                             std::lround (to.y * scale)));
      };

    const auto width = gtk_widget_get_width (graph);
    const auto height = gtk_widget_get_height (graph);
    move (width / 2, height / 3);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    move (width / 2, height / 2);
    _wait ([&] { return settings ().points.size () == 7; });
    _input ("mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    const auto point = settings ().points[3];
    // at base 3 the middle of the graph reads (sqrt(4)-1)/3
    if (std::abs (point.x - 1. / 3) > .008
        || std::abs (point.y - 1. / 3) > .008 || !gtk_widget_has_focus (graph))
      return 11;
    _input ("key Up");
    _wait (
        [&]
          {
            return std::abs (settings ().points[3].y - point.y - .001) < 1e-6;
          });
    gtk_test_widget_wait_for_draw (graph);
    move (width / 2, height / 2);
    _input ("click 5");
    _wait ([&]
             { return std::abs (settings ().points[3].y - point.y) < 1e-6; });
    gtk_test_widget_wait_for_draw (graph);
    move (width / 2, height / 2);
    _input ("click 3");
    _wait ([&] { return settings ().points == original.points; });
    move (width * 3 / 4, height / 3);
    _input ("keydown ctrl click 1 keyup ctrl");
    _wait ([&] { return settings ().points.size () == 7; });
    _input ("click --repeat 2 --delay 90 1");
    _wait ([&] { return settings ().points == original.points; });
    if (settings ().exposure_bias != 0 || settings ().exposure_stops != 2.25f
        || settings ().exposure_fusion != 2)
      return 12;
    if (!panels->reset (id) || settings ().exposure_fusion
        || gtk_widget_get_visible (bias) || gtk_widget_get_visible (shift))
      return 13;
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
            && std::string_view (label) == "cubic spline")
          break;
        ++selected;
      }
    if (selected == guint (g_menu_model_get_n_items (model))
        || !gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", selected)
        || settings ().points.size () != 2
        || settings ().method != interpolation::cubic_spline)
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
    const auto &kept = item.params.as<ops::basecurve_settings> ();
    if (kept.points.size () != 2 || kept.method != interpolation::cubic_spline
        || !reopened.panels ()->focus (item.id))
      return 16;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
