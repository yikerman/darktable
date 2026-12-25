/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"
#include <cmath>

using namespace dt;

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.colorize",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers;
    const auto path = paths.home / "color.tif";
    cases::write_chart (path);
    const auto version
        = import_photos (store, events, std::array{ prepare_import (path) })
              .front ();
    darkroom room (app, store, events, workers);
    auto wait = [&]
      {
        while (room.busy ())
          g_main_context_iteration (nullptr, true);
      };
    if (!room.open (version))
      return 2;
    wait ();
    if (!room.add_operation ("colorize"))
      return 3;
    wait ();

    auto &editor = room.current ()->document.editor;
    const auto original = editor.current ();
    const auto id = original->stack.back ().id;
    auto *hue = room.panels ()->control (id);
    auto *button = gtk_widget_get_last_child (gtk_widget_get_parent (hue));
    if (!gtk_widget_get_sensitive (button))
      return 4;
    g_signal_emit_by_name (button, "clicked");
    wait ();
    auto *canvas = room.canvas ();
    gtk_test_widget_wait_for_draw (canvas);
    const auto green = canvas_mapping (canvas)->forward ({ 1, 1 });
    graphene_point_t on_canvas{ float (green.x), float (green.y) }, on_window;
    if (!gtk_widget_compute_point (canvas, GTK_WIDGET (room.window ()),
                                   &on_canvas, &on_window))
      return 5;
    const auto scale = gtk_widget_get_scale_factor (canvas);
    const auto move = "xdotool search --onlyvisible --name ^darktable$ "
                      "mousemove --window %1 "
                      + std::to_string (int (on_window.x * scale)) + " "
                      + std::to_string (int (on_window.y * scale))
                      + " click 1";
    int status;
    if (!g_spawn_command_line_sync (move.c_str (), nullptr, nullptr, &status,
                                    nullptr)
        || status)
      return 6;
    while (editor.current () == original)
      g_main_context_iteration (nullptr, true);
    wait ();
    const auto &picked
        = std::get<operation_values> (editor.current ()->stack.back ().params);
    if (std::abs (picked.get ("hue") - 1.f / 3) > 1e-6f
        || picked.get ("saturation") != 1)
      return 7;
    room.current ()->actions.send (editor.id (), undo{});
    if (editor.current () != original)
      return 8;
  }
  g_object_unref (app);
}
