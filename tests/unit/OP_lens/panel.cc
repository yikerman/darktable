/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lens/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <source_location>

using namespace dt;

static void
_wait (auto ready,
       std::source_location caller = std::source_location::current ())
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
    g_error ("timeout at line %u", caller.line ());
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.lens",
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
  const ops::lens_settings adjusted{ .method = ops::lens_method::manual,
                                     .v_strength = .5f };
  save_preset (store, "manual", { adjusted, { "method", "v_strength" } });
  auto *host = open_window (app, "lens correction");
  gtk::owned<GtkWidget> stale;
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("lens"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    const auto params = [&]
      {
        return present (find_instance (*editor.current (), id))
            .params.as<ops::lens_settings> ();
      };
    auto *method = GTK_DROP_DOWN (panels->field (id, "method"));
    auto *override = GTK_CHECK_BUTTON (panels->field (id, "tca_override"));
    auto *red = panels->field (id, "tca_r");
    if (!method || !override || !red || gtk_widget_get_visible (red)
        || g_list_model_get_n_items (gtk_drop_down_get_model (method)) != 2)
      return 5;
    gtk_check_button_set_active (override, true);
    _wait ([&] { return gtk_widget_get_visible (red); });
    if (!params ().tca_override)
      return 6;
    gtk_spin_button_set_value (bauhaus::entry (red), 1.001);
    if (params ().tca_r != 1.001f)
      return 7;
    room.history (false);
    if (params ().tca_r != 1)
      return 8;
    room.history (true);
    if (params ().tca_r != 1.001f)
      return 9;
    if (!panels->reset (id) || params () != ops::lens_settings{})
      return 10;
    gtk_drop_down_set_selected (method, 1);
    _wait (
        [&]
          {
            return !gtk_widget_get_visible (
                panels->field (id, "modify_flags"));
          });
    if (params ().method != ops::lens_method::manual)
      return 11;
    stale = gtk::hold (GTK_WIDGET (method));
    if (!panels->preset (id, "manual") || params () != adjusted)
      return 12;
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });
  }
  gtk_drop_down_set_selected (GTK_DROP_DOWN (stale.get ()), 0);
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 13;
    _wait ([&] { return !room.busy (); });
    const auto &item
        = room.current ()->document.editor.current ()->stack.back ();
    if (item.params != operation_values (adjusted)
        || !room.panels ()->focus (item.id))
      return 14;
    auto *box = gtk_widget_get_parent (room.panels ()->control (item.id));
    for (auto *w = gtk_widget_get_first_child (box); w;
         w = gtk_widget_get_next_sibling (w))
      if (GTK_IS_EXPANDER (w) && gtk_widget_get_visible (w))
        gtk_expander_set_expanded (GTK_EXPANDER (w), true);
    auto *manual = room.panels ()->field (item.id, "v_strength");
    if (!manual || gtk_spin_button_get_value (bauhaus::entry (manual)) != 50)
      return 15;
    auto *mask = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (manual));
    const auto before = room.current ()->document.editor.current ();
    gtk_toggle_button_set_active (mask, true);
    _wait ([&] { return !room.busy (); });
    const auto frame = room.view ()->accepted ();
    if (!frame || !frame->request->options.mask_view ()
        || frame->request->options.through
        || frame->request->options.view->id != item.id
        || !frame->frame->mask_displayed)
      return 17;
    gtk_toggle_button_set_active (mask, false);
    _wait ([&] { return !room.busy (); });
    if (room.view ()->accepted ()->frame->mask_displayed)
      return 18;
    gtk_toggle_button_set_active (mask, true);
    if (room.current ()->document.editor.current () != before
        || !room.panels ()->reset (item.id)
        || gtk_toggle_button_get_active (mask))
      return 16;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
