/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/scalepixels/settings.h"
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
  auto *app = gtk_application_new ("org.darktable.test.scalepixels",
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
  constexpr ops::scalepixels_settings adjusted{ 1.33f };
  save_preset (store, "desqueeze", { adjusted, { "pixel_aspect_ratio" } });
  auto *host = open_window (app, "scale pixels");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("scalepixels"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *control = panels->control (id);
    gtk_test_accessible_assert_property (bauhaus::track (control),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "pixel aspect ratio");
    auto *spin = bauhaus::entry (control);
    auto *range = gtk_spin_button_get_adjustment (spin);
    if (gtk_widget_get_next_sibling (control)
        || std::string_view (gtk_widget_get_tooltip_text (control))
               != "adjust pixel aspect ratio"
        || gtk_adjustment_get_lower (range) != .5
        || gtk_adjustment_get_upper (range) != 2
        || gtk_adjustment_get_step_increment (range) != .01
        || gtk_spin_button_get_digits (spin) != 2
        || gtk_spin_button_get_value (spin) != 1
        || !gtk_widget_get_focusable (bauhaus::track (control)))
      return 5;

    const auto matches = [&] (float ratio)
      {
        return present (find_instance (*editor.current (), id)).params
               == operation_values (ops::scalepixels_settings{ ratio });
      };
    gtk_spin_button_set_value (spin, .5);
    if (!matches (.5f))
      return 6;
    gtk_spin_button_set_value (spin, 2);
    if (!matches (2))
      return 7;
    room.history (false);
    if (!matches (.5f))
      return 8;
    room.history (true);
    if (!matches (2))
      return 9;
    bauhaus::reset (control);
    if (!matches (1))
      return 10;
    gtk_spin_button_set_value (spin, 1.5);
    if (!panels->reset (id) || !matches (1))
      return 11;
    if (!operation ("scalepixels").presets.empty ()
        || !panels->preset (id, "desqueeze")
        || !matches (adjusted.pixel_aspect_ratio))
      return 12;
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
      return 13;
    _wait ([&] { return !reopened.busy (); });
    const auto &item
        = reopened.current ()->document.editor.current ()->stack.back ();
    if (item.params != operation_values (adjusted)
        || !reopened.panels ()->focus (item.id))
      return 14;
    auto *control = reopened.panels ()->control (item.id);
    if (std::abs (gtk_spin_button_get_value (bauhaus::entry (control)) - 1.33)
        > 1e-6)
      return 15;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
