/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/nlmeans/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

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
  auto *app = gtk_application_new ("org.darktable.test.nlmeans",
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
  constexpr ops::nlmeans_settings adjusted{ 7, 350, .75f, .2f };
  save_preset (store, "faint stars",
               { adjusted, { "radius", "strength", "luma", "chroma" } });
  auto *host = open_window (app, "astrophoto denoise");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("nlmeans"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    const auto controls = [&] (panel_stack &stack, instance_id current)
      {
        std::array<GtkWidget *, 4> widgets;
        auto *widget = stack.control (current);
        for (auto &control : widgets)
          {
            if (!widget)
              g_error ("missing astrophoto control");
            control = widget;
            widget = gtk_widget_get_next_sibling (widget);
          }
        if (widget)
          g_error ("unexpected astrophoto control");
        return widgets;
      };
    auto [radius, strength, luma, chroma] = controls (*panels, id);
    const std::array labels{ "patch size", "strength", "luma", "chroma" };
    const std::array tooltips{ "radius of the patches to match",
                               "strength of the effect",
                               "how much to smooth brightness",
                               "how much to smooth colors" };
    const std::array initial{ 2., 50., 50., 100. };
    const std::array upper{ 10., 100000., 100., 100. };
    const std::array soft{ 4., 100., 100., 100. };
    const auto widgets = controls (*panels, id);
    for (int i = 0; i < 4; ++i)
      {
        auto *track = bauhaus::track (widgets[i]);
        auto *spin = bauhaus::entry (widgets[i]);
        auto *range = gtk_spin_button_get_adjustment (spin);
        gtk_test_accessible_assert_property (
            track, GTK_ACCESSIBLE_PROPERTY_LABEL, labels[i]);
        if (gtk_adjustment_get_lower (range) != 0
            || gtk_adjustment_get_upper (range) != upper[i]
            || bauhaus::visible_limits (widgets[i]).soft_max != soft[i]
            || gtk_spin_button_get_digits (spin) != 0
            || gtk_spin_button_get_value (spin) != initial[i]
            || !gtk_widget_get_focusable (track)
            || g_strcmp0 (gtk_widget_get_tooltip_text (widgets[i]),
                          tooltips[i]))
          return 5;
      }
    const auto matches = [&] (ops::nlmeans_settings settings)
      {
        return present (find_instance (*editor.current (), id)).params
               == operation_values (settings);
      };
    gtk_spin_button_set_value (bauhaus::entry (radius), 7);
    gtk_spin_button_set_value (bauhaus::entry (strength), 350);
    gtk_spin_button_set_value (bauhaus::entry (luma), 75);
    gtk_spin_button_set_value (bauhaus::entry (chroma), 20);
    if (!matches (adjusted))
      return 6;
    room.history (false);
    if (!matches ({ 7, 350, .75f, 1 })
        || gtk_spin_button_get_value (bauhaus::entry (chroma)) != 100)
      return 7;
    room.history (true);
    if (!matches (adjusted))
      return 8;
    bauhaus::reset (luma);
    if (!matches ({ 7, 350, .5f, .2f }))
      return 9;
    if (!panels->reset (id) || !matches ({}))
      return 10;
    for (int i = 0; i < 4; ++i)
      if (gtk_spin_button_get_value (bauhaus::entry (widgets[i]))
          != initial[i])
        return 11;
    if (!panels->preset (id, "faint stars") || !matches (adjusted))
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
    auto *panels = reopened.panels ();
    if (item.params != operation_values (adjusted) || !panels->focus (item.id))
      return 14;
    auto *slider = panels->control (item.id);
    for (const double value : { 7., 350., 75., 20. })
      {
        if (!slider
            || std::abs (gtk_spin_button_get_value (bauhaus::entry (slider))
                         - value)
                   > 1e-5)
          return 15;
        slider = gtk_widget_get_next_sibling (slider);
      }
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
