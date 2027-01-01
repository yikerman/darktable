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
    auto &editor = room.current ()->document.editor;
    room.current ()->actions.send (
        editor.id (), set_colors{ { .working = DT_COLORSPACE_LIN_REC709 } });
    if (!room.add_operation ("colorize"))
      return 3;
    wait ();

    const auto id = editor.current ()->stack.back ().id;
    const auto pick = [&] (point_in<space::shown> point)
      {
        auto *hue = room.panels ()->control (id);
        auto *button = gtk_widget_get_last_child (hue);
        if (!gtk_widget_get_sensitive (button))
          g_error ("picker is inactive");
        g_signal_emit_by_name (button, "clicked");
        wait ();
        const auto before = editor.current ();
        auto *canvas = room.canvas ();
        gtk_test_widget_wait_for_draw (canvas);
        const auto pixel = canvas_mapping (canvas)->forward (point);
        graphene_point_t on_canvas{ float (pixel.x), float (pixel.y) },
            on_window;
        if (!gtk_widget_compute_point (canvas, GTK_WIDGET (room.window ()),
                                       &on_canvas, &on_window))
          g_error ("missing canvas bounds");
        const auto scale = gtk_widget_get_scale_factor (canvas);
        const auto move = "xdotool search --onlyvisible --name ^darktable$ "
                          "mousemove --window %1 "
                          + std::to_string (int (on_window.x * scale)) + " "
                          + std::to_string (int (on_window.y * scale))
                          + " click 1";
        int status;
        if (!g_spawn_command_line_sync (move.c_str (), nullptr, nullptr,
                                        &status, nullptr)
            || status)
          g_error ("failed to click canvas");
        while (editor.current () == before)
          g_main_context_iteration (nullptr, true);
        wait ();
        return before;
      };
    const auto original = pick ({ 1, 1 });
    const auto &picked = editor.current ()->stack.back ().params;
    if (std::abs (picked.get ("hue") - 1.f / 3) > 1e-6f
        || picked.get ("saturation") != 1)
      g_error ("picked green hue %.9g, saturation %.9g", picked.get ("hue"),
               picked.get ("saturation"));
    room.current ()->actions.send (editor.id (), undo{});
    if (editor.current () != original)
      return 8;
    room.current ()->actions.send (
        editor.id (), set_colors{ { .working = DT_COLORSPACE_LIN_REC2020 } });
    wait ();
    if (editor.current ()->working != DT_COLORSPACE_LIN_REC2020)
      return 9;
    // linear Rec.709 patch (.375, .25, .5) after a working-space round trip
    pick ({ 4, 1 });
    const auto &midtone = editor.current ()->stack.back ().params;
    if (std::abs (midtone.get ("hue") - .75827941f) > 1e-4f
        || std::abs (midtone.get ("saturation") - .27250335f) > 1e-4f)
      g_error ("picked hue %g, saturation %g", midtone.get ("hue"),
               midtone.get ("saturation"));
  }
  g_object_unref (app);
}
