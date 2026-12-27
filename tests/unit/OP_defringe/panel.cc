/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/defringe/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <source_location>

using namespace dt;
using ops::defringe_mode;
using ops::defringe_settings;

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
  auto *app = gtk_application_new ("org.darktable.test.defringe",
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
  constexpr defringe_settings adjusted{ defringe_mode::static_threshold, 7.5f,
                                        12 };
  save_preset (store, "sign edge",
               { adjusted, { "op_mode", "radius", "thresh" } });
  auto *host = open_window (app, "defringe");
  gtk::owned<GtkWidget> held;
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("defringe"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *mode = GTK_DROP_DOWN (panels->field (id, "op_mode"));
    auto *radius = panels->field (id, "radius");
    auto *threshold = panels->field (id, "thresh");
    auto *warning = gtk_widget_get_prev_sibling (GTK_WIDGET (mode));
    if (!GTK_IS_LABEL (warning)
        || !gtk_widget_has_css_class (warning, "dt_warning")
        || std::string_view (gtk_label_get_text (GTK_LABEL (warning)))
               != "this module is deprecated. please use the chromatic "
                  "aberration module instead."
        || gtk_widget_get_next_sibling (GTK_WIDGET (mode)) != radius
        || gtk_widget_get_next_sibling (radius) != threshold
        || gtk_widget_get_next_sibling (threshold))
      return 5;
    gtk_test_accessible_assert_role (mode, GTK_ACCESSIBLE_ROLE_COMBO_BOX);
    auto *choices = GTK_STRING_LIST (gtk_drop_down_get_model (mode));
    if (g_list_model_get_n_items (G_LIST_MODEL (choices)) != 3
        || std::string_view (gtk_string_list_get_string (choices, 0))
               != "global average (fast)"
        || std::string_view (gtk_string_list_get_string (choices, 1))
               != "local average (slow)"
        || std::string_view (gtk_string_list_get_string (choices, 2))
               != "static threshold (fast)"
        || !gtk_widget_grab_focus (GTK_WIDGET (mode)))
      return 6;
    auto *rad = bauhaus::entry (radius);
    auto *thresh = bauhaus::entry (threshold);
    if (gtk_spin_button_get_digits (rad) != 2
        || gtk_spin_button_get_digits (thresh) != 2
        || gtk_adjustment_get_lower (gtk_spin_button_get_adjustment (rad))
               != .5
        || gtk_adjustment_get_upper (gtk_spin_button_get_adjustment (rad))
               != 20
        || gtk_adjustment_get_lower (gtk_spin_button_get_adjustment (thresh))
               != .5
        || gtk_adjustment_get_upper (gtk_spin_button_get_adjustment (thresh))
               != 128)
      return 7;

    const auto matches = [&] (defringe_settings settings)
      {
        return present (find_instance (*editor.current (), id)).params
               == operation_values (settings);
      };
    const auto displays = [&] (defringe_settings settings)
      {
        return gtk_drop_down_get_selected (mode) == unsigned (settings.op_mode)
               && gtk_spin_button_get_value (rad) == settings.radius
               && gtk_spin_button_get_value (thresh) == settings.thresh;
      };
    if (!matches ({}) || !displays ({}))
      return 8;
    gtk_drop_down_set_selected (mode, 1);
    gtk_spin_button_set_value (rad, 7.5);
    gtk_spin_button_set_value (thresh, 12);
    gtk_drop_down_set_selected (mode, 2);
    if (!matches (adjusted))
      return 9;
    room.history (false);
    const defringe_settings local{ defringe_mode::local_average, 7.5f, 12 };
    if (!matches (local) || !displays (local))
      return 10;
    room.history (true);
    if (!matches (adjusted) || !displays (adjusted))
      return 11;
    bauhaus::reset (radius);
    if (!matches ({ defringe_mode::static_threshold, 4, 12 }))
      return 12;
    if (!panels->reset (id) || !matches ({}) || !displays ({}))
      return 13;
    if (!operation ("defringe").presets.empty ()
        || !panels->preset (id, "sign edge") || !matches (adjusted)
        || !displays (adjusted))
      return 14;
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });

    held = gtk::hold (GTK_WIDGET (mode));
  }
  gtk_drop_down_set_selected (GTK_DROP_DOWN (held.get ()), 0);
  {
    darkroom reopened (app, store, events, workers, host);
    if (!reopened.open (version))
      return 17;
    _wait ([&] { return !reopened.busy (); });
    const auto &item
        = reopened.current ()->document.editor.current ()->stack.back ();
    auto *panels = reopened.panels ();
    if (item.params != operation_values (adjusted) || !panels->focus (item.id))
      return 18;
    if (gtk_drop_down_get_selected (
            GTK_DROP_DOWN (panels->field (item.id, "op_mode")))
            != 2
        || gtk_spin_button_get_value (
               bauhaus::entry (panels->field (item.id, "radius")))
               != 7.5
        || gtk_spin_button_get_value (
               bauhaus::entry (panels->field (item.id, "thresh")))
               != 12)
      return 19;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
