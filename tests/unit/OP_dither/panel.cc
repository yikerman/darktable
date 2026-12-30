/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/dither/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool condition,
        std::source_location caller = std::source_location::current ())
{
  if (!condition)
    g_error ("dither panel test at line %u", caller.line ());
}

static void
_wait (auto ready)
{
  const auto deadline = g_get_monotonic_time () + 4 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready ());
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  auto *app = gtk_application_new ("org.darktable.test.dither",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _check (apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ());
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.output / "chart.tif";
  cases::write_chart (path);
  const auto version = import_source (store, events, path);
  auto *host = open_window (app, "dither or posterize");
  constexpr auto adjusted = dither_settings{ dither_method::random, -37.625f };
  using controls = std::pair<gtk::owned<GtkWidget>, gtk::owned<GtkWidget>>;
  std::optional<controls> old;
  {
    darkroom room (app, store, events, workers, host);
    _check (room.open (version));
    _wait ([&] { return !room.busy (); });
    _check (room.add_operation ("dither"));
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    _check (panels->focus (id));
    auto *damping = panels->control (id);
    auto *method = GTK_DROP_DOWN (gtk_widget_get_next_sibling (damping));
    auto *entry = bauhaus::entry (damping);
    _check (
        gtk_adjustment_get_lower (gtk_spin_button_get_adjustment (entry))
            == -200
        && gtk_adjustment_get_upper (gtk_spin_button_get_adjustment (entry))
               == 0
        && gtk_spin_button_get_digits (entry) == 3
        && gtk_spin_button_get_value (entry) == -100);
    _check (!gtk_widget_get_visible (damping)
            && gtk_drop_down_get_selected (method)
                   == unsigned (dither_method::automatic)
            && g_list_model_get_n_items (gtk_drop_down_get_model (method))
                   == 18);
    const auto matches = [&] (dither_settings settings)
      {
        return present (find_instance (*editor.current (), id)).params
               == operation_values (settings);
      };
    const auto choose = [&] (dither_method selection)
      {
        gtk_drop_down_set_selected (method, unsigned (selection));
        _check (gtk_widget_get_visible (damping)
                == (selection == dither_method::random));
      };
    choose (dither_method::random);
    gtk_spin_button_set_value (entry, adjusted.damping);
    _check (matches (adjusted));
    choose (dither_method::fs1_gray);
    _check (matches ({ dither_method::fs1_gray, adjusted.damping }));
    choose (dither_method::random);
    _check (matches (adjusted)
            && gtk_spin_button_get_value (entry) == adjusted.damping);
    room.history (false);
    _check (matches ({ dither_method::fs1_gray, adjusted.damping })
            && !gtk_widget_get_visible (damping));
    room.history (true);
    _check (matches (adjusted) && gtk_widget_get_visible (damping));
    bauhaus::reset (damping);
    _check (matches ({ dither_method::random, -100 }));
    _check (panels->reset (id) && matches ({})
            && !gtk_widget_get_visible (damping));
    gtk_test_widget_wait_for_draw (GTK_WIDGET (method));
    auto *preset = panels->menu (id);
    _wait ([&] { return !panels->loading_recipe (); });
    _check (preset
            && gtk_widget_activate_action (GTK_WIDGET (preset),
                                           "prompt.activate", "u", 1u)
            && matches ({ dither_method::automatic, -200 }));
    choose (dither_method::random);
    _check (gtk_spin_button_get_value (entry) == -200);
    gtk_spin_button_set_value (entry, adjusted.damping);
    _check (matches (adjusted));
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });
    old.emplace (gtk::hold (damping), gtk::hold (GTK_WIDGET (method)));
  }
  {
    darkroom room (app, store, events, workers, host);
    _check (room.open (version));
    _wait ([&] { return !room.busy (); });
    const auto edit = room.current ()->document.editor.current ();
    const auto &item = edit->stack.back ();
    _check (item.params == operation_values (adjusted)
            && room.panels ()->focus (item.id));
    auto *damping = room.panels ()->control (item.id);
    _check (gtk_widget_get_visible (damping)
            && gtk_spin_button_get_value (bauhaus::entry (damping))
                   == adjusted.damping);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (old->second.get ()), 1);
    gtk_spin_button_set_value (bauhaus::entry (old->first.get ()), -10);
    _check (*room.current ()->document.editor.current () == *edit);
  }
  old.reset ();
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
