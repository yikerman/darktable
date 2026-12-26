/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorcontrast/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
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
  auto *app = gtk_application_new ("org.darktable.test.colorcontrast",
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
  constexpr ops::colorcontrast_settings adjusted{ 1.5f, .5f };
  save_preset (store, "opponent gains",
               { adjusted, { "a_steepness", "b_steepness" } });
  auto *host = open_window (app, "color contrast");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("colorcontrast"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *a = panels->control (id);
    auto *b = gtk_widget_get_next_sibling (a);
    if (!b || gtk_widget_get_next_sibling (b))
      return 5;
    gtk_test_accessible_assert_property (bauhaus::track (a),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "green-magenta contrast");
    gtk_test_accessible_assert_property (bauhaus::track (b),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "blue-yellow contrast");
    for (auto *slider : { a, b })
      {
        auto *spin = bauhaus::entry (slider);
        auto *range = gtk_spin_button_get_adjustment (spin);
        if (gtk_adjustment_get_lower (range) != 0
            || gtk_adjustment_get_upper (range) != 5
            || gtk_spin_button_get_digits (spin) != 2
            || gtk_spin_button_get_value (spin) != 1
            || !gtk_widget_get_focusable (bauhaus::track (slider)))
          return 6;
      }

    const auto matches = [&] (ops::colorcontrast_settings settings)
      {
        return present (find_instance (*editor.current (), id)).params
               == operation_values (settings);
      };
    gtk_spin_button_set_value (bauhaus::entry (a), 1.5);
    if (!matches ({ 1.5f, 1 }))
      return 7;
    gtk_spin_button_set_value (bauhaus::entry (b), .5);
    if (!matches (adjusted))
      return 8;
    room.history (false);
    if (!matches ({ 1.5f, 1 }))
      return 9;
    room.history (true);
    if (!matches (adjusted))
      return 10;
    bauhaus::reset (a);
    if (!matches ({ 1, .5f }))
      return 11;
    if (!panels->reset (id) || !matches ({}))
      return 12;
    if (!operation ("colorcontrast").presets.empty ()
        || !panels->preset (id, "opponent gains") || !matches (adjusted))
      return 13;
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });
  }
  {
    darkroom reopened (app, store, events, workers, host);
    if (!reopened.open (version))
      return 14;
    _wait ([&] { return !reopened.busy (); });
    const auto &item
        = reopened.current ()->document.editor.current ()->stack.back ();
    if (item.params != operation_values (adjusted)
        || !reopened.panels ()->focus (item.id))
      return 15;
    auto *a = reopened.panels ()->control (item.id);
    auto *b = gtk_widget_get_next_sibling (a);
    if (gtk_spin_button_get_value (bauhaus::entry (a)) != 1.5
        || gtk_spin_button_get_value (bauhaus::entry (b)) != .5)
      return 16;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
