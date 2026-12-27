/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorcorrection/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <format>
#include <fstream>
#include <source_location>

using namespace dt;

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timed out at %u", site.line ());
}

static void
_send (std::string_view sequence)
{
  const auto command
      = std::format ("xdotool search --onlyvisible --name ^dt-correction$ "
                     "windowfocus --sync %1 {}",
                     sequence);
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("failed to replay %s", command.c_str ());
}

static void
_at (GtkWidget *area, double a, double b, std::string_view action = {})
{
  const auto width = gtk_widget_get_width (area);
  const auto height = gtk_widget_get_height (area);
  const graphene_point_t from{ float (5 + (width - 10) * (.5 + a / 80)),
                               float (4 + (height - 10) * (.5 - b / 80)) };
  graphene_point_t to;
  if (!gtk_widget_compute_point (area, GTK_WIDGET (gtk_widget_get_root (area)),
                                 &from, &to))
    g_error ("missing grid bounds");
  const auto scale = gtk_widget_get_scale_factor (area);
  _send (std::format ("mousemove --window %1 {} {} {}",
                      std::lround (to.x * scale), std::lround (to.y * scale),
                      action));
}

static void
_double_click (GtkWidget *area, double a, double b)
{
  int interval = 0;
  g_object_get (gtk_widget_get_settings (area), "gtk-double-click-time",
                &interval, nullptr);
  _at (area, a, b,
       std::format ("sleep {} click --repeat 2 --delay 50 1",
                    (interval + 20) / 1000.));
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "original";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &actions = image->actions;
  auto &editor = image->document.editor;
  using settings = ops::colorcorrection_settings;
  const instance_id id{ 1 };
  if (actions.send (editor.id (), add_instance{ { id, settings{} } })
      != action_result::changed)
    return 1;
  const auto read = [&]
    {
      return present (find_instance (*editor.current (), id))
          .params.as<settings> ();
    };
  const auto matches = [&] (const settings &expected)
    { return operation_values (read ()) == operation_values (expected); };
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-correction");
  gtk_window_set_default_size (window, 320, 540);
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  constexpr settings cooling{ .hia = .95f, .hib = -4.5f, .loa = -3.55f };
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    auto *area = panels.control (id);
    auto *slider = gtk_widget_get_next_sibling (gtk_widget_get_parent (area));
    gtk_test_widget_wait_for_draw (area);
    if (gtk_widget_get_width (area) != gtk_widget_get_height (area))
      return 3;
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (area), GTK_ACCESSIBLE_PROPERTY_LABEL, "grid");
    gtk_test_accessible_assert_property (
        bauhaus::track (slider), GTK_ACCESSIBLE_PROPERTY_LABEL, "saturation");
    auto *entry = bauhaus::entry (slider);
    auto *adjustment = gtk_spin_button_get_adjustment (entry);
    if (gtk_adjustment_get_lower (adjustment) != -3
        || gtk_adjustment_get_upper (adjustment) != 3
        || std::abs (gtk_adjustment_get_step_increment (adjustment) - .01)
               > 1e-6
        || gtk_spin_button_get_value (entry) != 1 || !matches ({}))
      return 4;
    gtk_spin_button_set_value (entry, -1);
    const auto before_drag = editor.current ();

    _at (area, 0, 0, "mousedown 1");
    _wait ([&] { return editor.dragging (); });
    _at (area, 11, 10);
    _wait ([&] { return read ().hia > 10; });
    _at (area, 22, -18, "mouseup 1");
    _wait ([&] { return !editor.dragging () && read ().hia > 21; });
    if (std::abs (read ().hib + 18) > .4 || read ().loa != 0
        || read ().lob != 0 || read ().saturation != -1)
      return 5;
    const auto after_highlights = editor.current ();
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != before_drag
        || actions.send (editor.id (), redo{}) != action_result::changed
        || editor.current () != after_highlights)
      return 6;

    _at (area, 0, 0, "mousedown 1");
    _wait ([&] { return editor.dragging (); });
    _at (area, -22, 18, "mouseup 1");
    _wait ([&] { return !editor.dragging () && read ().loa < -21; });
    const auto moved = read ();
    if (moved.hia <= 21 || std::abs (moved.lob - 18) > .4)
      return 7;

    _at (area, moved.loa, moved.lob);
    _wait ([&] { return gtk_widget_has_focus (area); });
    _send ("key Right Control+Up Shift+Down KP_Left");
    _wait ([&]
             { return std::abs (read ().lob - (moved.lob - 4.95f)) < .001f; });
    if (read ().loa != moved.loa || read ().hia != moved.hia
        || read ().hib != moved.hib)
      return 8;
    const auto nudged = read ();

    _double_click (area, nudged.loa, nudged.lob);
    _wait ([&] { return read ().loa == 0 && read ().lob == 0; });
    if (read ().hia != moved.hia || read ().hib != moved.hib
        || read ().saturation != -1)
      return 9;
    _double_click (area, moved.hia, moved.hib);
    _wait ([&] { return matches ({ .saturation = -1 }); });
    _at (area, -26, 22, "click 5");
    _wait ([&] { return matches ({ .saturation = -1.1f }); });
    _double_click (area, -26, 22);
    _wait (
        [&]
          { return matches ({}) && gtk_spin_button_get_value (entry) == 1; });

    auto *menu = panels.menu (id);
    if (!menu
        || !gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", 3u)
        || !matches (cooling) || !panels.reset (id) || !matches ({})
        || actions.send (editor.id (), undo{}) != action_result::changed
        || !matches (cooling))
      return 10;
    _at (area, cooling.hia, cooling.hib, "mousedown 1");
    _wait ([&] { return editor.dragging (); });
    _at (area, 30, 30);
    _wait ([&] { return !matches (cooling); });
    _send ("key Escape mouseup 1");
    _wait ([&] { return !editor.dragging () && matches (cooling); });

    _at (area, cooling.hia, cooling.hib, "mousedown 1");
    _wait ([&] { return editor.dragging (); });
    _at (area, 20, 20);
    _wait ([&] { return !matches (cooling); });
  }
  _send ("mouseup 1");
  if (editor.dragging () || !matches (cooling)
      || !image->document.save (store, events))
    return 11;
  auto reopened = std::make_shared<bound_image> (store, version, events);
  if (*reopened->document.editor.current () != *editor.current ())
    return 12;
  {
    panel_stack panels (host, store, reopened, events, {}, 0, editor_panels (),
                        {});
    if (!panels.focus (id) || !GTK_IS_DRAWING_AREA (panels.control (id)))
      return 13;
  }
  gtk_window_destroy (window);
}
