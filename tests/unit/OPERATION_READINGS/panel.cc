/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorharmonizer/palette.h"
#include "ops/highlights/settings.h"
#include "ops/hotpixels/settings.h"
#include "ops/rgbcurve/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <format>
#include <latch>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("preview failed at line %u", at.line ());
}

static void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 10 * G_TIME_SPAN_SECOND;
  do
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (ready ())
        return;
      g_usleep (1000);
    }
  while (g_get_monotonic_time () < deadline);
  g_error ("preview timed out at line %u", at.line ());
}

static void
_pointer (const char *command)
{
  int status = 0;
  _check (
      g_spawn_command_line_sync (command, nullptr, nullptr, &status, nullptr)
      && !status);
}

static void
_preview (GtkApplication *app, const cases::profile &paths)
{
  // at 2x the initial Xvfb pointer opens the quick access tooltip while
  // switching photos, triggering GTK 4.24.2's duplicate frame submission
  _pointer ("xdotool mousemove 1 1");
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto raw = paths.output / "no_clip.dng",
             clipped = paths.output / "clip.dng";
  cases::write_sensor (raw, { input_kind::bayer }, [] (int x, int y)
                         { return x == 23 && y == 15 ? .5f : .015625f; });
  cases::write_sensor (clipped, { input_kind::bayer }, [] (int x, int y)
                         { return x > 30 && y > 30 ? 1.f : .015625f; });
  const auto imported = import_photos (
      store, events,
      std::array{ prepare_import (raw), prepare_import (clipped) });
  darkroom room (app, store, events, workers);
  const auto finish = [&]
    {
      _wait ([&] { return !room.busy (); });
      _check (room.error ().empty () && room.current ());
    };
  _check (room.open (imported[0]));
  finish ();
  auto first = room.current ();
  auto &editor = first->document.editor;
  const auto high = cases::step<highlights_settings> (*editor.current ()).id;
  const auto enabled
      = [&] { return find_instance (*editor.current (), high)->enabled; };
  _check (!enabled () && editor.revisions ().size () == 2);
  room.history (false);
  finish ();
  _check (enabled () && editor.revisions ().size () == 2);
  _check (!room.view ()->accepted ()->frame->readings.at (high).as<bool> ());
  room.history (true);
  finish ();
  _check (!enabled ());
  room.history (false);
  finish ();
  _check (enabled ());
  _check (room.add_operation ("hotpixels"));
  finish ();
  const auto hot = cases::step<hotpixels_settings> (*editor.current ()).id;
  auto *row = gtk_widget_get_parent (room.panels ()->field (hot, "markfixed"));
  auto label = gtk::hold (GTK_LABEL (gtk_widget_get_last_child (row)));
  const auto text
      = [&] { return std::string_view (gtk_label_get_text (label.get ())); };
  _check (text () == "fixed 1 pixel");
  gtk_widget_set_visible (room.canvas (), false);
  _check (text ().empty ());
  gtk_widget_set_visible (room.canvas (), true);
  finish ();
  _check (text () == "fixed 1 pixel");
  bool stale = false;
  auto changed = gtk::connect (label.get (), "notify::label",
                               [&]
                                 {
                                   if (text () == "fixed 0 pixels")
                                     stale = true;
                                 });
  const auto hold = [&] (std::latch &resume)
    {
      auto gate
          = workers.submit ([&resume] (std::stop_token) { resume.wait (); });
      _check (
          first->actions.send (
              editor.id (),
              replace_settings{ hot, hotpixels_settings{ .threshold = 1 } })
          == action_result::changed);
      while (g_main_context_iteration (nullptr, false))
        {
        }
      _check (room.busy () && text ().empty ());
      return present (std::move (gate));
    };
  std::latch undo_gate (1);
  auto blocked = hold (undo_gate);
  room.history (false);
  undo_gate.count_down ();
  blocked.get ();
  finish ();
  _check (!stale && text () == "fixed 1 pixel");
  std::latch next_gate (1);
  auto pending = hold (next_gate);
  _check (room.open (imported[1]));
  next_gate.count_down ();
  pending.get ();
  finish ();
  _check (!stale && text ().empty ());
  const auto image = room.current ();
  const auto &other = image->document.editor;
  const auto &highlights
      = cases::step<highlights_settings> (*other.current ());
  _check (highlights.enabled && other.revisions ().size () == 1);
  _check (room.view ()
              ->accepted ()
              ->frame->readings.at (highlights.id)
              .as<bool> ());
  const auto meter = [&]
    {
      const auto bound = room.current ();
      const auto &edit = bound->document.editor;
      const auto target = cases::step<exposure_settings> (*edit.current ()).id;
      _check (
          bound->actions.send (
              edit.id (),
              replace_settings{ target, exposure_settings{ .deflicker = true,
                                                           .percentile = 100,
                                                           .target = -2 } })
          == action_result::changed);
      finish ();
    };
  meter ();
  _check (room.open (imported[0]));
  finish ();
  _check (room.current () != first && text ().empty ());
  const auto &saved = room.current ()->document.editor;
  _check (saved.revisions ().size () == 1
          && cases::step<highlights_settings> (*saved.current ()).enabled);

  meter ();
  // the same percentile and target follow each photograph without an edit
  for (int n : { 1, 0 })
    {
      _check (room.open (imported[n]));
      finish ();
      const auto &edit = room.current ()->document.editor;
      const auto target = cases::step<exposure_settings> (*edit.current ()).id;
      auto *field = room.panels ()->field (target, "target");
      auto *label = GTK_LABEL (
          gtk_widget_get_last_child (gtk_widget_get_next_sibling (field)));
      const auto code = n ? 4160. : 2112.;
      const auto value = -2 - std::log2 ((code - 160) / 4000);
      _check (edit.revisions ().size () == 1
              && gtk_label_get_text (label)
                     == std::format ("{:.2f} EV", value));
    }

  _check (room.add_operation ("colorharmonizer"));
  finish ();
  const auto root = room.current ()->document.editor.current ();
  const auto harmony = cases::step<colorharmonizer_settings> (*root).id;
  _check (!room.view ()->accepted ()->frame->readings.contains (harmony));
  _check (room.panels ()->focus (harmony));
  _wait (
      [&]
        {
          return !room.busy ()
                 && room.view ()->accepted ()->frame->readings.contains (
                     harmony);
        });
  auto *detect
      = gtk_widget_get_next_sibling (room.panels ()->control (harmony));
  g_signal_emit_by_name (detect, "clicked");
  finish ();
  _check (room.current ()->document.editor.current () != root);
  _check (room.panels ()->focus (hot));
  _wait (
      [&]
        {
          return !room.busy ()
                 && !room.view ()->accepted ()->frame->readings.contains (
                     harmony);
        });
}

static void
_graph (const cases::profile &paths)
{
  constexpr instance_id id{ 4 }, second{ 5 };
  edit image{};
  image.stack
      = { { id, rgbcurve_settings{} }, { second, rgbcurve_settings{} } };
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  const auto panels = editor_panels ();
  const auto item = std::ranges::find (panels, std::string_view ("rgbcurve"),
                                       &panel_definition::name);
  int height = 0;
  for (int pass = 0; pass < 3; ++pass)
    {
      settings_store store (paths.config / "graphs");
      panel_context context{ editor, actions, events, {}, .0f };
      context.preferences = &store;
      _check (context.linear_histogram () == (pass != 0));
      auto panel = item->build (context, pass == 2 ? second : id);
      auto *graph = gtk_widget_get_next_sibling (
          gtk_widget_get_next_sibling (panel.primary));
      auto *window = GTK_WINDOW (gtk_window_new ());
      gtk_window_set_title (window, "dt-graph-height");
      gtk_window_set_default_size (window, 304, 448);
      auto *sidebar = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
      gtk_scrolled_window_set_policy (sidebar, GTK_POLICY_NEVER,
                                      GTK_POLICY_AUTOMATIC);
      gtk_scrolled_window_set_child (sidebar, panel.widget);
      gtk_window_set_child (window, GTK_WIDGET (sidebar));
      gtk_window_present (window);
      _wait (
          [&]
            {
              return gtk_widget_get_mapped (graph)
                     && gtk_widget_get_width (graph) > 0
                     && gtk_widget_get_height (graph)
                            == (pass == 1 ? height
                                          : gtk_widget_get_width (graph));
            });
      if (!pass)
        {
          store.set_text ("plugins/darkroom/histogram", "histogram", "linear");
          const auto send = [&] (int y, std::string_view gesture)
            {
              graphene_point_t p{ 120.f, float (y) }, q{};
              _check (gtk_widget_compute_point (graph, GTK_WIDGET (window), &p,
                                                &q));
              const int scale = gtk_widget_get_scale_factor (graph);
              auto command = std::format (
                  "xdotool search --onlyvisible --name ^dt-graph-height$ "
                  "windowfocus --sync mousemove --window %@ {} {} {}",
                  std::lround (q.x * scale), std::lround (q.y * scale),
                  gesture);
              _pointer (command.c_str ());
            };
          const int original = gtk_widget_get_height (graph);
          send (original - 3, "mousedown 1");
          send (original - 37, "mouseup 1");
          _wait ([&]
                   { return gtk_widget_get_height (graph) < original - 25; });
          const int dragged = gtk_widget_get_height (graph);
          send (60, "keydown Shift_L keydown Alt_L click 5 keyup Alt_L keyup "
                    "Shift_L");
          _wait ([&] { return gtk_widget_get_height (graph) == dragged + 1; });
          height = gtk_widget_get_height (graph);
          store.save ();
        }
      _check (editor.revisions ().size () == 1 && !editor.dragging ());
      panel.unbind ();
      gtk_window_destroy (window);
    }
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.readings",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _preview (app, paths);
  _graph (paths);
  g_object_unref (app);
}
