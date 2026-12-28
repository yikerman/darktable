/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/curve.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <source_location>

using namespace dt;

static void
_wait (auto ready,
       std::source_location line = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timeout at %u", line.line ());
}

static void
_send (const std::string &sequence)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + sequence).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("failed to replay %s", sequence.c_str ());
}

static std::string
_move (GtkWidget *widget, double x, double y)
{
  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (
          widget, GTK_WIDGET (gtk_widget_get_root (widget)), &bounds))
    g_error ("missing widget bounds");
  const int scale = gtk_widget_get_scale_factor (widget);
  return "search --onlyvisible --name ^dt-panels$ mousemove --window %1 "
         + std::to_string (
             int ((bounds.origin.x + bounds.size.width * x) * scale))
         + " "
         + std::to_string (
             int ((bounds.origin.y + bounds.size.height * y) * scale));
}

static GtkWidget *
_named (GtkWidget *widget, const char *name)
{
  if (GTK_IS_BUTTON (widget) && gtk_widget_get_mapped (widget)
      && g_strcmp0 (gtk_button_get_label (GTK_BUTTON (widget)), name) == 0)
    return widget;
  for (auto *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = _named (child, name))
      return found;
  return nullptr;
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.panels",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  if (!apply_theme (gdk_display_get_default (),
                    { .colors = palette::dark, .icons = true })
           .empty ())
    return 2;
  work_queue workers (2);
  edit_events events;
  catalog_store store (paths.database);
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto version = import_source (store, events, file);
  const auto other = duplicate_version (store, events, version);
  constexpr instance_id curve{ 4 }, first{ 17 }, second{ 2 };
  auto initial = document_session::open (store, version);
  auto image = *initial.editor.current ();
  image.stack = { { curve, defaults ("velvia") },
                  { first, exposure_settings{ 1 } },
                  { second, exposure_settings{ -1 }, true, mask_id{ 6 } } };
  image.stack[1].name = std::string (140, 'x');
  image.masks = { { mask_id{ 6 }, { first, .5f } } };
  initial.editor.apply (cases::valid (image));
  if (!initial.save (store, events))
    return 3;
  save_preset (store, "raised_light",
               { exposure_settings{ 2, -.25f }, { "ev", "black" } });

  auto *host = open_window (app, "dt-panels");
  gtk_window_set_decorated (host, false);
  gtk_window_set_default_size (host, 590, 440);
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 4;
    _wait ([&] { return !room.busy (); });
    auto *panels = room.panels ();
    if (!panels || !room.error ().empty ())
      return 5;
    auto first_image = room.current ();
    auto &editor = first_image->document.editor;
    auto &actions = first_image->actions;
    auto original = editor.current ();
    auto *graph = bauhaus::track (panels->control (curve));
    gtk_test_widget_wait_for_draw (graph);
    _send ("search --onlyvisible --name ^dt-panels$ windowfocus --sync");
    _wait ([&] { return gtk_window_is_active (host); });
    if (gtk_widget_get_width (GTK_WIDGET (host)) > 610)
      return 6;
    _send (_move (graph, .2, .5) + " mousedown 1 " + _move (graph, .3, .5));
    _wait ([&] { return bool (editor.dragging ()); });
    _send (_move (graph, .5, .5) + " mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    const auto edited = editor.accepted ();
    if (edited->stack[0].params == image.stack[0].params
        || editor.revisions ().size () != 2
        || edited->stack[1] != image.stack[1])
      return 7;

    panels->show (panel_page::history);
    auto *take = _named (GTK_WIDGET (host), "take snapshot");
    if (!take)
      return 20;
    auto *original_row = _named (GTK_WIDGET (host), "0   original");
    if (!original_row)
      return 22;
    g_signal_emit_by_name (take, "clicked");
    g_signal_emit_by_name (original_row, "clicked");
    if (editor.current () != original || editor.revisions ().size () != 2)
      return 8;
    g_signal_emit_by_name (gtk_widget_get_next_sibling (_named (
                               GTK_WIDGET (host), "compare snapshot 1")),
                           "clicked");
    _wait ([&] { return !room.busy (); });
    if (room.view (true)->accepted ()->request->closure.root != edited
        || room.view ()->accepted ()->request->closure.root != original
        || editor.current () != original)
      return 9;
    const auto comparison = room.view (true)->accepted ();

    panels->show (panel_page::quick);
    panels->show (panel_page::masks);
    if (!panels->focus (first) || editor.current () != original
        || editor.revisions ().size () != 2)
      return 10;
    if (!panels->preset (second, "raised_light")
        || editor.revisions ().size () != 2)
      return 11;
    _wait ([&] { return !room.busy (); });
    if (room.view (true)->accepted () != comparison)
      return 21;
    gtk_window_close (room.window (true));
    const auto changed = editor.current ();
    if (changed->stack[1] != original->stack[1]
        || changed->stack[2].coverage != mask_id{ 6 }
        || changed->stack[2].params.as<exposure_settings> ().black != -.25f
        || gtk_spin_button_get_value (
               bauhaus::entry (panels->control (second)))
               != 2)
      return 12;
    if (actions.send (editor.id (), select_revision{ edited })
            != action_result::rejected
        || actions.send (editor.id (),
                         replace_settings{ first, defaults ("velvia") })
               != action_result::rejected)
      return 13;
    if (!panels->reset (second) || editor.revisions ().size () != 3
        || editor.current ()->stack[2].params.as<exposure_settings> ().ev != 0)
      return 14;

    panels->focus (first);
    auto *menu = panels->menu (first);
    if (!menu)
      return 15;
    auto *controllers = gtk_widget_observe_controllers (GTK_WIDGET (menu));
    gboolean handled = false;
    for (guint i = 0; i < g_list_model_get_n_items (controllers) && !handled;
         ++i)
      {
        auto *controller = g_list_model_get_item (controllers, i);
        if (GTK_IS_EVENT_CONTROLLER_KEY (controller))
          g_signal_emit_by_name (controller, "key-pressed", GDK_KEY_r, 0,
                                 GDK_CONTROL_MASK, &handled);
        g_object_unref (controller);
      }
    g_object_unref (controllers);
    gtk_popover_popdown (menu);
    if (!handled || editor.revisions ().size () != 4
        || editor.current ()->stack[1].params.as<exposure_settings> ().ev != 0)
      return 16;
    _wait ([&] { return !room.busy (); });

    auto *stale = room.exposure_slider (first);
    g_object_ref (stale);
    room.set_panels (editor_panels ());
    const auto before = editor.current ();
    gtk_spin_button_set_value (bauhaus::entry (stale), 2.5);
    g_object_unref (stale);
    if (editor.current () != before || room.exposure_slider (first) == stale)
      return 17;
    auto *active = bauhaus::track (room.panels ()->control (curve));
    gtk_test_widget_wait_for_draw (active);
    _send (_move (active, .2, .5) + " mousedown 1 " + _move (active, .5, .5));
    _wait ([&] { return bool (editor.dragging ()); });
    if (!room.open (other))
      return 18;
    _wait ([&] { return !room.busy (); });
    _send ("mouseup 1");
    if (editor.dragging () || editor.current () != before
        || room.exposure_slider (first)
        || room.current ()->document.editor.revisions ().size () != 1)
      return 19;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
