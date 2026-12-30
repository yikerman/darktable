/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/sigmoid/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/settings.hpp"
#include "ui/gui/workspace.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool condition,
        std::source_location at = std::source_location::current ())
{
  if (!condition)
    g_error ("failed line %u", at.line ());
}

static void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), at);
}

static void
_preferences (const std::filesystem::path &file, panel_context context,
              instance_id id)
{
  const auto definitions = editor_panels ();
  const auto builder
      = std::ranges::find (definitions, std::string_view ("sigmoid"),
                           &panel_definition::name)
            ->build;
  for (const bool expanded : { false, true })
    {
      settings_store preferences (file);
      context.preferences = &preferences;
      auto panel = builder (context, id);
      auto keep = gtk::hold (panel.widget);
      auto *primaries
          = GTK_EXPANDER (gtk_widget_get_last_child (panel.widget));
      auto *luminance = GTK_EXPANDER (
          gtk_widget_get_prev_sibling (GTK_WIDGET (primaries)));
      for (auto *section : { primaries, luminance })
        {
          _check (bool (gtk_expander_get_expanded (section)) == expanded);
          gtk_expander_set_expanded (section, true);
        }
      panel.unbind ();
      gtk_expander_set_expanded (primaries, false);
      gtk_expander_set_expanded (luminance, false);
      preferences.save ();
    }
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  auto *app = gtk_application_new ("org.darktable.test.sigmoid",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _check (apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ());
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.home / "chart.tif";
  cases::write_chart (path);
  const auto version = import_source (store, events, path);
  auto *host = open_window (app, "sigmoid");
  const auto open_photo = [&] (darkroom &room)
    {
      _check (room.open (version));
      _wait ([&] { return !room.busy (); });
    };
  constexpr sigmoid_settings custom{ .base = sigmoid_primaries::display_p3,
                                     .red_inset = .25f };
  instance_id id{};
  gtk::owned<GtkWidget> late;
  {
    darkroom room (app, store, events, workers, host);
    open_photo (room);
    _check (room.add_operation ("sigmoid"));
    auto &editor = room.current ()->document.editor;
    id = editor.current ()->stack.back ().id;
    _preferences (paths.config / "sigmoid-prefs",
                  { editor, room.current ()->actions, events, {}, 0 }, id);
    auto &panels = *room.panels ();
    _check (panels.focus (id) && panels.focused () == id);
    auto *root = gtk_widget_get_parent (panels.control (id));
    const panel_content panel{ root };
    auto *method = GTK_DROP_DOWN (field_control (panel, "method"));
    auto *hue = field_control (panel, "hue");
    auto *base = GTK_DROP_DOWN (field_control (panel, "base"));
    auto *red = bauhaus::entry (field_control (panel, "red_inset"));
    auto *primaries = GTK_EXPANDER (gtk_widget_get_last_child (root));
    auto *luminance = gtk_widget_get_prev_sibling (GTK_WIDGET (primaries));
    const auto visible = [&] (bool per_channel)
      {
        _check (bool (gtk_widget_get_visible (hue)) == per_channel);
        _check (bool (gtk_widget_get_visible (GTK_WIDGET (primaries)))
                == per_channel);
        _check (gtk_widget_get_visible (luminance));
      };
    const auto matches = [&] (const sigmoid_settings &expected)
      {
        _check (present (find_instance (*editor.current (), id))
                    .params.as<sigmoid_settings> ()
                == expected);
      };

    visible (true);
    matches ({});
    _check (!gtk_expander_get_expanded (primaries));
    _check (gtk_widget_get_focusable (bauhaus::track (panels.control (id))));
    gtk_expander_set_expanded (primaries, true);
    gtk_drop_down_set_selected (base, int (custom.base));
    gtk_spin_button_set_value (red, 25);
    matches (custom);

    gtk_drop_down_set_selected (method, int (sigmoid_method::rgb_ratio));
    visible (false);
    auto ratio = custom;
    ratio.method = sigmoid_method::rgb_ratio;
    matches (ratio);
    room.history (false);
    visible (true);
    matches (custom);
    _check (gtk_expander_get_expanded (primaries));
    _check (gtk_spin_button_get_value (red) == 25);
    room.history (true);
    visible (false);
    matches (ratio);
    gtk_drop_down_set_selected (method, int (sigmoid_method::per_channel));
    visible (true);
    matches (custom);
    _check (gtk_spin_button_get_value (red) == 25);
    _check (panels.reset (id));
    matches ({});
    _check (gtk_spin_button_get_value (red) == 0);
    const auto &spec = operation ("sigmoid");
    for (const auto &choice : spec.presets)
      {
        auto *menu = panels.menu (id);
        _check (menu && cases::activate_preset (menu, choice.label));
        const auto expected
            = preset (spec.name, choice).as<sigmoid_settings> ();
        matches (expected);
        visible (expected.method == sigmoid_method::per_channel);
      }
    _check (cases::activate_preset (panels.menu (id),
                                    "scene-referred default (default)"));
    matches ({});
    gtk_drop_down_set_selected (base, int (custom.base));
    gtk_spin_button_set_value (red, 25);
    gtk_drop_down_set_selected (method, int (sigmoid_method::rgb_ratio));
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });
    late = gtk::hold (GTK_WIDGET (method));
  }
  {
    darkroom reopened (app, store, events, workers, host);
    open_photo (reopened);
    auto &editor = reopened.current ()->document.editor;
    const auto saved = editor.current ();
    const auto values
        = present (find_instance (*saved, id)).params.as<sigmoid_settings> ();
    _check (values.method == sigmoid_method::rgb_ratio
            && values.base == custom.base
            && values.red_inset == custom.red_inset);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (late.get ()), 0);
    _check (editor.current () == saved);
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
