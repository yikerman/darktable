/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/soften/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <array>
#include <cmath>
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
  auto *app = gtk_application_new ("org.darktable.test.soften",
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
  constexpr ops::soften_settings adjusted{ 74, 0, 1, 36 };
  save_preset (store, "soft light",
               { adjusted, { "size", "saturation", "brightness", "amount" } });
  auto *host = open_window (app, "dt-soften");

  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("soften"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    constexpr std::array labels{ "size", "saturation", "brightness", "mix" };
    constexpr std::array initial{ 50., 100., .33, 50. };
    auto *slider = panels->control (id);
    std::array<GtkWidget *, 4> controls{};
    for (std::size_t i = 0; i < controls.size (); ++i)
      {
        if (!slider)
          return 5;
        controls[i] = slider;
        auto *track = bauhaus::track (slider);
        gtk_test_accessible_assert_role (GTK_ACCESSIBLE (track),
                                         GTK_ACCESSIBLE_ROLE_SLIDER);
        gtk_test_accessible_assert_property (
            GTK_ACCESSIBLE (track), GTK_ACCESSIBLE_PROPERTY_LABEL, labels[i]);
        auto *spin = bauhaus::entry (slider);
        auto *range = gtk_spin_button_get_adjustment (spin);
        if (gtk_adjustment_get_lower (range) != (i == 2 ? -2 : 0)
            || gtk_adjustment_get_upper (range) != (i == 2 ? 2 : 100)
            || gtk_spin_button_get_digits (spin) != 2
            || std::abs (gtk_spin_button_get_value (spin) - initial[i]) > 1e-6
            || !gtk_widget_get_focusable (track))
          return 6;
        slider = gtk_widget_get_next_sibling (slider);
      }

    const auto matches = [&] (ops::soften_settings settings)
      {
        return present (find_instance (*editor.current (), id)).params
               == operation_values (settings);
      };
    if (slider || !matches ({}))
      return 7;
    auto *brightness = bauhaus::track (controls[2]);
    gtk_window_present (host);
    gtk_test_widget_wait_for_draw (brightness);
    if (!gtk_widget_grab_focus (brightness))
      return 8;
    int status;
    if (!g_spawn_command_line_sync ("xdotool search --onlyvisible --name "
                                    "^dt-soften$ windowfocus --sync "
                                    "key Return ctrl+a 1 Return",
                                    nullptr, nullptr, &status, nullptr)
        || status)
      return 9;
    _wait ([&] { return matches ({ 50, 100, 1, 50 }); });
    if (editor.dragging ())
      return 10;
    gtk_spin_button_set_value (bauhaus::entry (controls[1]), 0);
    if (!matches ({ 50, 0, 1, 50 }))
      return 11;
    room.history (false);
    if (!matches ({ 50, 100, 1, 50 }))
      return 12;
    room.history (true);
    if (!matches ({ 50, 0, 1, 50 }))
      return 13;
    bauhaus::reset (controls[2]);
    if (!matches ({ 50, 0, .33f, 50 }))
      return 14;
    if (!panels->reset (id) || !matches ({}))
      return 15;
    if (!operation ("soften").presets.empty ()
        || !panels->preset (id, "soft light") || !matches (adjusted))
      return 16;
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
      return 17;
    _wait ([&] { return !reopened.busy (); });
    const auto &item
        = reopened.current ()->document.editor.current ()->stack.back ();
    if (item.params != operation_values (adjusted)
        || !reopened.panels ()->focus (item.id))
      return 18;
    auto *slider = reopened.panels ()->control (item.id);
    for (const double value : { 74, 0, 1, 36 })
      {
        if (gtk_spin_button_get_value (bauhaus::entry (slider)) != value)
          return 19;
        slider = gtk_widget_get_next_sibling (slider);
      }
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
