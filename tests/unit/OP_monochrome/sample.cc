/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <source_location>

using namespace dt;

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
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

static std::string
_move (GtkWidget *canvas, point_in<space::shown> point)
{
  const auto p = canvas_mapping (canvas)->forward (point);
  const graphene_point_t from{ float (p.x), float (p.y) };
  graphene_point_t to;
  if (!gtk_widget_compute_point (
          canvas, GTK_WIDGET (gtk_widget_get_root (canvas)), &from, &to))
    g_error ("missing canvas bounds");
  const auto scale = gtk_widget_get_scale_factor (canvas);
  return " mousemove --window %1 " + std::to_string (int (to.x * scale)) + " "
         + std::to_string (int (to.y * scale));
}

static void
_send (const std::string &events)
{
  const auto command
      = "xdotool search --onlyvisible --name ^dt-mono$" + events;
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("failed to replay %s", command.c_str ());
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.monochrome",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  {
    edit_events events;
    catalog_store store (paths.database);
    work_queue queue;
    const auto path = paths.output / "chart.tif";
    cases::write_chart (path);
    const auto version = import_source (store, events, path);
    auto doc = document_session::open (store, version);
    auto image = *doc.editor.current ();
    image.working = DT_COLORSPACE_LIN_REC709;
    const instance_id id{ 7 };
    image.stack = { { id, defaults ("monochrome") },
                    { instance_id{ 8 }, crop_settings{ .2f, 0, .8f, 1 } } };
    doc.editor.apply (cases::valid (image));
    if (!doc.save (store, events))
      return 2;
    darkroom room (app, store, events, queue);
    gtk_window_set_title (room.window (), "dt-mono");
    if (!room.open (version))
      return 3;
    _wait ([&] { return !room.busy (); });
    auto &editor = room.current ()->document.editor;
    const auto original = editor.current ();
    auto *area = room.panels ()->control (id);
    auto *button
        = gtk_widget_get_last_child (gtk_widget_get_next_sibling (area));
    auto *canvas = room.canvas ();
    auto request = [&]
      {
        g_signal_emit_by_name (button, "clicked");
        _wait ([&] { return !room.busy (); });
        gtk_test_widget_wait_for_draw (canvas);
      };
    if (!room.panels ()->focus (id) || !gtk_widget_get_sensitive (button))
      return 4;
    request ();
    const auto initial = editor.current ();
    if (initial == original)
      return 9;
    const auto green = _move (canvas, { 0, 1 }),
               blue = _move (canvas, { 1, 1 });
    _send (_move (canvas, { 1.75, 1 }) + " mousedown 1");
    auto *controllers = gtk_widget_observe_controllers (canvas);
    const auto dragging = [&]
      {
        for (guint i = 0; i < g_list_model_get_n_items (controllers); ++i)
          {
            auto *c = g_list_model_get_item (controllers, i);
            const bool active = GTK_IS_GESTURE_DRAG (c)
                                && gtk_gesture_is_active (GTK_GESTURE (c));
            g_object_unref (c);
            if (active)
              return true;
          }
        return false;
      };
    _wait (dragging);
    // shifting the canvas mid-drag must not move the blue sample under the
    // first corner
    pan_canvas (canvas, .7 * canvas_mapping (canvas)->scale, 0);
    _send (_move (canvas, { 0, 1 }) + " mouseup 1");
    _wait ([&] { return editor.current () != initial && !room.busy (); });
    fit_canvas (canvas);
    auto read = [&] { return editor.current ()->stack[0].params; };
    const auto p = read ();
    // linear Rec.709 primaries converted individually to Lab D50 by LittleCMS
    if (std::abs (p.get ("a") - (-79.27312 + 68.28760) / 2) > .001
        || std::abs (p.get ("b") - (80.98968 - 112.03388) / 2) > .001
        || std::abs (p.get ("size")
                     - (79.27312 + 68.28760 + 80.98968 + 112.03388) / 128)
               > .001)
      return 5;
    room.current ()->actions.send (editor.id (), undo{});
    if (editor.current () != initial || editor.revisions ().size () != 3)
      return 6;
    request ();
    if (read () != p)
      return 10;
    const auto before_cancel = editor.current ();
    _send (green + " mousedown 1");
    _wait (dragging);
    _send (blue + " key Escape mouseup 1");
    _wait ([&] { return !dragging () && !room.busy (); });
    // the gesture has released the canvas
    const auto shown = room.view ()->accepted ();
    _send (green + " mousedown 1");
    _wait (dragging);
    _send (" mouseup 1");
    _wait ([&] { return !dragging () && !room.busy (); });
    g_object_unref (controllers);
    if (room.view ()->accepted () != shown)
      return 11;
    if (editor.current () != before_cancel || !room.error ().empty ())
      return 7;
    request ();
    const auto before_green = editor.current ();
    _send (green + " click 1");
    _wait ([&] { return editor.current () != before_green && !room.busy (); });
    if (std::abs (read ().get ("a") + 79.27312) > .001
        || std::abs (read ().get ("b") - 80.98968) > .001
        || read ().get ("size") != .5f)
      return 8;
  }
  g_object_unref (app);
}
