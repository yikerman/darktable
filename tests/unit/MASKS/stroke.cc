/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/masks/editor.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <cstring>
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

static GtkWidget *
_tool (GtkWidget *root, const char *name)
{
  if (!std::strcmp (gtk_widget_get_name (root), name))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *tool = _tool (w, name))
      return tool;
  return nullptr;
}

static GtkGesture *
_pen (GtkWidget *widget)
{
  GListModel *controllers = gtk_widget_observe_controllers (widget);
  GtkGesture *pen = nullptr;
  for (guint i = 0; i < g_list_model_get_n_items (controllers); ++i)
    {
      auto *controller = g_list_model_get_item (controllers, i);
      if (GTK_IS_GESTURE_STYLUS (controller))
        pen = GTK_GESTURE (controller);
      else
        g_object_unref (controller);
    }
  g_object_unref (controllers);
  return pen;
}

static std::string
_move (GtkWidget *canvas, point_in<space::shown> sample)
{
  const auto p = canvas_mapping (canvas)->forward (sample);
  const graphene_point_t from{ float (p.x), float (p.y) };
  graphene_point_t to;
  if (!gtk_widget_compute_point (
          canvas, GTK_WIDGET (gtk_widget_get_root (canvas)), &from, &to))
    g_error ("missing canvas bounds");
  const auto scale = gtk_widget_get_scale_factor (canvas);
  return " mousemove --window %1 " + std::to_string (int (to.x * scale)) + " "
         + std::to_string (int (to.y * scale));
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.masks",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue queue{ 2 };
    const auto file = paths.output / "chart.tif";
    cases::write_chart (file);
    const auto a = import_source (store, events, file);
    const instance_id operation{ 1 };
    auto doc = document_session::open (store, a);
    auto initial = *doc.editor.current ();
    initial.stack = { { operation, exposure_settings{ 1 } },
                      { instance_id{ 2 }, crop_settings{ .2f, 0, .8f, 1 } } };
    doc.editor.apply (cases::valid (initial));
    if (!doc.save (store, events))
      return 2;

    darkroom room (app, store, events, queue);
    gtk_window_set_title (room.window (), "dt-masks");
    if (!room.open (a))
      return 3;
    _wait ([&] { return !room.busy (); });
    auto bound = room.current ();
    auto &editor = bound->document.editor;
    auto *canvas = room.canvas ();
    room.panels ()->show (panel_page::masks);
    const auto lookup = [&] (const char *name)
      { return _tool (GTK_WIDGET (room.window ()), name); };
    const auto arm = [&]
      {
        auto *tool = lookup ("mask-brush");
        g_signal_emit_by_name (tool, "clicked");
        _wait ([&] { return lookup ("brush_smoothing"); });
        gtk_test_widget_wait_for_draw (canvas);
      };
    _wait (
        [&]
          {
            auto *tool = lookup ("mask-brush");
            return tool && gtk_widget_get_mapped (tool);
          });
    const auto original = editor.current ();
    arm ();
    auto *smoothing = lookup ("brush_smoothing");
    if (lookup ("pressure_sensitivity")
        || bauhaus::offered (smoothing)->selected != 1
        || !bauhaus::choose_text (smoothing, "high"))
      return 17;
    bauhaus::reset (smoothing);
    if (bauhaus::offered (smoothing)->selected != 1
        || editor.current () != original)
      return 18;
    const auto start = _move (canvas, { .5, 1 });
    const auto end = _move (canvas, { 1.5, 1 });
    const auto drag = "xdotool search --onlyvisible --name ^dt-masks$" + start
                      + " mousedown 1" + end + " mouseup 1";
    int status;
    if (!g_spawn_command_line_sync (drag.c_str (), nullptr, nullptr, &status,
                                    nullptr)
        || status)
      return 5;
    _wait (
        [&]
          {
            return editor.current () != original && !editor.dragging ()
                   && !room.busy ();
          });
    const auto first = editor.current ();
    if (!room.error ().empty () || editor.revisions ().size () != 2
        || first->masks.size () != 2)
      return 6;
    const auto root = *first->stack.front ().coverage;
    const auto id = std::get<mask_group> (first->masks.at (root).value)
                        .members.at (0)
                        .child;
    const auto &line = std::get<stroke> (first->masks.at (id).value);
    const auto &points = line.knots;
    // the photograph is cropped after the mask producer. samples are relative
    // to the full original
    if (!line.linear_falloff || points.size () != 2 || !points.front ().out
        || !points.back ().in || points.front ().radius != .05f
        || points.front ().hardness != .66f || points.front ().density != 1
        || std::abs (points.front ().point.x - .4f) > .01f
        || std::abs (points.back ().point.x - .6f) > .01f
        || std::abs (points.front ().point.y - .5f) > .01f)
      return 7;
    _wait ([&] { return !lookup ("brush_smoothing"); });
    arm ();
    if (!bauhaus::choose_text (lookup ("brush_smoothing"), "low")
        || editor.current () != first)
      return 19;
    auto *pen = _pen (canvas);
    if (!pen)
      return 8;
    zoom_canvas (canvas, canvas_mapping (canvas)->forward ({ 1, 1 }), 1.5);
    const auto p = canvas_mapping (canvas)->forward ({ 1, 1 });
    g_signal_emit_by_name (pen, "down", p.x, p.y);
    const auto held = editor.current ();
    const auto &members
        = std::get<mask_group> (held->masks.at (root).value).members;
    if (members.size () != 2
        || !std::get<stroke> (held->masks.at (members.back ().child).value)
                .linear_falloff)
      return 23;
    g_signal_emit_by_name (pen, "motion", p.x + 10, p.y + 10);
    if (!editor.dragging () || editor.current () == first)
      return 9;
    g_signal_emit_by_name (pen, "cancel", nullptr);
    g_signal_emit_by_name (pen, "up", p.x + 10, p.y + 10);
    if (editor.current () != first || editor.dragging ()
        || editor.revisions ().size () != 2)
      return 10;
    _wait ([&] { return !lookup ("brush_smoothing"); });
    // the previous stroke is immediately editable after Escape
    g_signal_emit_by_name (pen, "down", p.x, p.y);
    if (!editor.dragging ())
      return 21;
    g_signal_emit_by_name (pen, "cancel", nullptr);
    if (editor.current () != first)
      return 22;
    bound->actions.send (editor.id (), undo{});
    if (editor.current () != original)
      return 11;
    bound->actions.send (editor.id (), redo{});
    arm ();
    if (bauhaus::offered (lookup ("brush_smoothing"))->selected != 0)
      return 20;

    g_signal_emit_by_name (pen, "down", p.x, p.y);
    if (!editor.dragging ())
      return 12;
    room.panels ()->show (panel_page::modules);
    _wait ([&] { return !editor.dragging (); });
    g_signal_emit_by_name (pen, "up", p.x, p.y);
    if (editor.current () != first || !room.save ())
      return 13;
    _wait ([&] { return !room.busy (); });
    if (*document_session::open (store, a).editor.current () != *first)
      return 14;
    if (!room.open (a))
      return 15;
    _wait ([&] { return !room.busy (); });
    g_signal_emit_by_name (pen, "down", p.x, p.y);
    g_signal_emit_by_name (pen, "up", p.x, p.y);
    if (room.current ()->document.editor.dragging ()
        || *room.current ()->document.editor.current () != *first)
      return 16;
    g_object_unref (pen);
  }
  g_object_unref (app);
}
