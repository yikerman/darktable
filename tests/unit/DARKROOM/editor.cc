/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <cstring>
#include <glib/gi18n.h>
#include <link.h>
#include <semaphore>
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

static void
_send (const std::string &sequence)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + sequence).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

static std::string
_move (GtkWidget *widget, double fraction)
{
  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (
          widget, GTK_WIDGET (gtk_widget_get_root (widget)), &bounds))
    g_error ("missing control bounds");
  const int scale = gtk_widget_get_scale_factor (widget);
  const int x = (bounds.origin.x + bounds.size.width * fraction) * scale;
  const int y = (bounds.origin.y + bounds.size.height * .5) * scale;
  return "search --onlyvisible --name ^dt-editor$ mousemove --window %1 "
         + std::to_string (x) + " " + std::to_string (y);
}

static int
_gtk3 (dl_phdr_info *module, size_t, void *)
{
  return std::strstr (module->dlpi_name, "libgtk-3.so")
         || std::strstr (module->dlpi_name, "libgdk-3.so");
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.editor",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  work_queue queue{ 2 };
  edit_events events;
  catalog_store store (paths.database);
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto a = import_source (store, events, file);
  const instance_id first{ 3 }, second{ 6 };
  const mask_id shared{ 5 };
  auto doc = document_session::open (store, a);
  edit initial = *doc.editor.current ();
  initial.working = DT_COLORSPACE_LIN_REC709;
  initial.output.type = DT_COLORSPACE_LIN_REC709;
  initial.stack = { { first, exposure_settings{ 1 }, true, shared },
                    { second, exposure_settings{ -1 }, true, shared },
                    { instance_id{ 9 }, exposure_settings{ 0, .02f } } };
  initial.masks = {
    { shared,
      { first, threshold{ guide::candidate, channel::red, .5f }, .5f } }
  };
  doc.editor.apply (cases::valid (initial));
  if (!doc.save (store, events))
    return 2;
  const auto b = duplicate_version (store, events, a);
  auto *host = open_window (app, "dt-editor");
  gtk_window_set_decorated (host, false);
  gtk_window_set_default_size (host, 575, 720);
  {
    darkroom room (app, store, events, queue, host);
    const auto settle = [&]
      {
        _wait ([&] { return !room.busy (); });
        if (!room.error ().empty ())
          g_error ("render failed %s", room.error ().c_str ());
      };
    if (!room.open (a))
      return 3;
    const auto monitor = bind_target (initial.output);
    const auto proof = bind_target (
        { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
    room.toggle_second ();
    gtk_window_set_title (room.window (true), "dt-proof");
    settle ();
    if (!room.current () || !room.exposure_slider (first)
        || !room.exposure_slider (second) || dl_iterate_phdr (_gtk3, nullptr))
      return 4;
    const auto old = room.current ();
    const auto original = old->document.editor.current ();
    const auto screen = room.view ()->accepted ();
    room.set_proof (proof);
    settle ();
    const auto simulated = room.view ()->accepted ();
    const auto paper = room.view (true)->accepted ();
    if (!screen || !paper || screen->request->closure.root != original
        || paper->request->closure.root != original
        || screen->frame->delivery != monitor || !simulated
        || simulated->frame->display->proof != proof
        || paper->frame->display->proof != proof
        || screen->frame->display->proof)
      return 5;
    const auto &pixels = screen->frame->pixels;
    // the red patch at 1.125 of its light, then a black level of .02
    if (std::abs (pixels (0, 1, 0) - (1.125f - .02f) / .98f) > .000005f
        || pixels (0, 1, 3) != .25f || pixels (0, 1, 2) >= 0
        || paper->frame->pixels (0, 1, 2) != 0)
      return 6;

    _send ("search --onlyvisible --name ^dt-proof$ windowmove %1 1200 0");
    _send ("search --onlyvisible --name ^dt-editor$ windowraise windowfocus "
           "--sync");
    _wait ([&] { return gtk_window_is_active (host); });
    auto *canvas = room.canvas ();
    gtk_test_widget_wait_for_draw (canvas);
    // this 5x3 chart already fits at more than the 1600% wheel limit
    set_magnification (canvas, { zoom_mode::fixed, 1. });
    const auto before = canvas_mapping (canvas).value ();
    _send (_move (canvas, .5) + " keydown ctrl click 4 keyup ctrl");
    _wait ([&] { return canvas_mapping (canvas)->scale > before.scale; });
    fit_canvas (canvas);
    zoom_canvas (canvas,
                 { gtk_widget_get_width (canvas) * .5,
                   gtk_widget_get_height (canvas) * .5 },
                 2.);
    const auto zoom = canvas_mapping (canvas).value ();
    _send (_move (canvas, .5) + " mousedown 1");
    _send (_move (canvas, .65) + " mouseup 1");
    _wait ([&] { return canvas_mapping (canvas)->origin.x > zoom.origin.x; });
    gtk_widget_queue_draw (canvas);
    gtk_test_widget_wait_for_draw (canvas);
    if (room.busy () || room.view ()->accepted () != simulated
        || room.view (true)->accepted () != paper || old->document.dirty ())
      return 7;

    auto *track = bauhaus::track (room.exposure_slider (first));
    _send (_move (track, .54) + " mousedown 1");
    _wait ([&] { return old->document.editor.dragging ().has_value (); });
    _send (_move (track, .61) + " mouseup 1");
    _wait ([&] { return !old->document.editor.dragging (); });
    settle ();
    const auto changed = old->document.editor.current ();
    if (changed == original || changed->stack[1] != initial.stack[1]
        || room.view ()->accepted ()->request->closure.root != changed
        || room.view (true)->accepted ()->request->closure.root != changed)
      return 8;
    _send ("key ctrl+z");
    _wait ([&] { return old->document.editor.current () == original; });
    settle ();

    // hold one proof on the worker until the other window has switched
    // sessions
    auto slow = room.view (true);
    auto started = std::make_shared<std::binary_semaphore> (0);
    auto release = std::make_shared<std::binary_semaphore> (0);
    const auto ticket = slow->request (paper->request);
    slow->poll (queue,
                [started, release, paper] (request_ptr, std::stop_token)
                  {
                    started->release ();
                    if (!release->try_acquire_for (std::chrono::seconds (6)))
                      throw std::runtime_error ("timed out");
                    return paper->frame;
                  });
    if (!started->try_acquire_for (std::chrono::seconds (2)))
      return 9;
    _send (_move (track, .67) + " mousedown 1");
    _wait ([&] { return old->document.editor.dragging ().has_value (); });
    if (!room.open (b) || old->document.editor.dragging ()
        || old->document.dirty ())
      return 10;
    settle ();
    const auto next = room.current ();
    if (next->document.version ().id != b
        || room.view (true)->accepted ()->id.session
               != next->document.editor.id ()
        || slow->accepted () || slow->current (ticket))
      return 11;
    release->release ();
    _send ("mouseup 1");
    if (!room.open (a))
      return 12;
    settle ();
    if (*room.current ()->document.editor.current () != initial
        || room.current ()->document.editor.id ()
               == old->document.editor.id ())
      return 13;
    gtk_window_close (room.window (true));
    if (room.view (true)->accepted () || !room.view ()->accepted ())
      return 14;
    room.toggle_second ();
    settle ();
    if (!room.view (true)->accepted ())
      return 15;

    const auto fresh = paths.output / "new.tif";
    cases::write_chart (fresh, 3);
    const auto imported = import_source (store, events, fresh);
    if (!room.open (imported))
      return 20;
    settle ();
    const auto &editor = room.current ()->document.editor;
    if (!editor.current ()->stack.empty ()
        || find_version (store, imported)->head)
      return 21;
    auto *grid = gtk_widget_get_first_child (gtk_window_get_child (host));
    auto *toolbar = gtk_grid_get_child_at (GTK_GRID (grid), 1, 0);
    auto *tools
        = gtk_widget_get_next_sibling (gtk_widget_get_first_child (toolbar));
    auto *button = gtk_widget_get_first_child (tools);
    while (button
           && std::strcmp (gtk_button_get_label (GTK_BUTTON (button)),
                           _ ("add exposure")))
      button = gtk_widget_get_next_sibling (button);
    if (!button)
      return 22;
    _send ("search --onlyvisible --name ^dt-editor$ windowraise windowfocus "
           "--sync");
    _send (_move (button, .5) + " click 1");
    _wait ([&] { return !editor.current ()->stack.empty (); });
    const auto old_id = editor.current ()->stack[0].id;
    _send ("key ctrl+z");
    _wait ([&] { return editor.current ()->stack.empty (); });
    _send (_move (button, .5) + " click 1");
    _wait ([&] { return !editor.current ()->stack.empty (); });
    const auto new_id = editor.current ()->stack[0].id;
    if (new_id == old_id || !room.exposure_slider (new_id))
      return 23;
    gtk_spin_button_set_value (bauhaus::entry (room.exposure_slider (new_id)),
                               .75);
    _wait ([&] { return !room.current ()->document.dirty (); });
    settle ();
    const auto saved = document_session::open (store, imported);
    if (*saved.editor.current () != *editor.current ()
        || saved.editor.current ()->stack[0].params.as<exposure_settings> ().ev
               != .75f)
      return 24;
  }
  if (g_list_length (gtk_application_get_windows (app)) != 1
      || gtk_window_get_child (host))
    return 16;
  gtk_window_destroy (host);
  {
    darkroom room (app, store, events, queue);
    if (!room.open (a))
      return 17;
    gtk_window_close (room.window ());
    if (room.busy ())
      return 18;
  }
  queue.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  if (gtk_application_get_windows (app))
    return 19;
  g_object_unref (app);
}
