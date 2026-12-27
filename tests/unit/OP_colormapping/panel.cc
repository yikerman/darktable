/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colormapping/panel.hpp"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <fstream>

using namespace dt;
using namespace dt::ops;

static mapping_palette
_sample (float shift)
{
  auto image = image_buffer::allocate (
      { 0, 0, 8, 2 }, { color_model::lab, channel_role::alpha });
  for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 8; ++x)
      {
        image (x, y, 0) = x < 2 ? 20 : 75;
        image (x, y, 1) = (x < 2 ? 40 : -30) + shift + 2 * y;
        image (x, y, 2) = (x < 2 ? 25 : -45) + 8 * (x % 2);
        image (x, y, 3) = 1;
      }
  return acquire_palette (image, 2);
}

int
main ()
{
  cases::profile profile;
  gtk_init ();
  catalog_store store (profile.database);
  edit_events events;
  settings_store preferences (profile.config / "settings");
  const instance_id id{ 3 };
  const auto old = profile.output / "reference";
  const auto path = profile.output / "destination";
  std::ofstream (old) << "reference";
  std::ofstream (path) << "destination";
  const auto version = import_source (store, events, path);
  const auto source = _sample (0), target = _sample (-10);
  std::function<void (std::optional<mapping_palette>)> complete;
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-colormapping");
  gtk_window_set_default_size (window, 280, 400);
  const auto edit_photo = [&] (bound_image &photo, bool first)
    {
      auto &editor = photo.document.editor;
      auto &actions = photo.actions;
      const auto session = editor.id ();
      panel_context context{ .editor = editor,
                             .actions = actions,
                             .events = events,
                             .facts = {},
                             .preferences = &preferences };
      const auto initial = colormapping_defaults (context, id);
      actions.send (session, add_instance{ { id, initial } });
      const auto current
          = [&] { return present (context.find<colormapping_settings> (id)); };
      auto panel = colormapping_panel (
          context, id,
          [&] (instance_id which, edit_session::snapshot snapshot, int count,
               auto receiver)
            {
              if (which != id || snapshot != editor.current () || count != 2)
                g_error ("invalid measurement request");
              complete = std::move (receiver);
            });
      auto subscription = events.subscribe (
          [&] (const edit_event &event)
            {
              if (const auto *live = std::get_if<live_edit> (&event);
                  live && session == live->session)
                panel.refresh (present (context.find (id)));
            });
      gtk_window_set_child (window, panel.widget);
      gtk_window_present (window);
      auto *buttons = gtk_widget_get_last_child (
          gtk_widget_get_first_child (panel.widget));
      auto *left = gtk_widget_get_first_child (buttons);
      auto *right = gtk_widget_get_last_child (buttons);
      auto *grid = gtk_widget_get_prev_sibling (buttons);
      gtk_test_widget_wait_for_draw (grid);
      gtk_test_accessible_assert_property (GTK_ACCESSIBLE (grid),
                                           GTK_ACCESSIBLE_PROPERTY_LABEL,
                                           "target clusters:");
      if (!gtk_widget_grab_focus (left) || !gtk_widget_grab_focus (right))
        g_error ("acquisition is not focusable");
      const auto set = [&] (const char *key, double value)
        {
          gtk_spin_button_set_value (
              bauhaus::entry (field_control (panel, key)), value);
        };
      const auto back = [&]
        {
          if (actions.send (session, undo{}) != action_result::changed)
            g_error ("no undo");
        };
      if (first)
        {
          if (current () != colormapping_settings{})
            g_error ("unexpected default");
          set ("n", 2);
          g_signal_emit_by_name (left, "clicked");
          complete (source);
          save_preset (store, "source", { current (), { "n", "source" } });
          preferences.save ();
        }
      else
        {
          if (current ().source != source || current ().n != 2
              || !current ().target.clusters.empty ())
            g_error ("lost source on navigation");
          g_signal_emit_by_name (left, "clicked");
          const auto superseded = complete;
          g_signal_emit_by_name (right, "clicked");
          superseded (target);
          complete (target);
          const auto mapped = current ();
          if (mapped.source != source || mapped.target != target)
            g_error ("wrong source or target");
          gtk_test_widget_wait_for_draw (grid);
          g_signal_emit_by_name (left, "clicked");
          complete (target);
          if (current ().source != target || current ().target != target)
            g_error ("source replacement failed");
          back ();
          if (current () != mapped)
            g_error ("source undo failed");
          set ("n", 5);
          if (current ().n != 5 || !current ().source.clusters.empty ()
              || !current ().target.clusters.empty ())
            g_error ("old clusters survived a count change");
          back ();
          g_signal_emit_by_name (right, "clicked");
          set ("dominance", 0);
          complete (source);
          set ("equalization", 100);
          if (current ().target != target || current ().dominance != 0
              || current ().equalization != 100)
            g_error ("stale update or control error");
          const auto before = current ();
          actions.send (session, replace_settings{ id, colormapping_defaults (
                                                           context, id) });
          if (current ().source != target || current ().active ()
              || current ().equalization != 50)
            g_error ("reset did not load last source");
          back ();
          if (current () != before || !photo.document.save (store, events))
            g_error ("reset undo or save failed");
        }
      g_signal_emit_by_name (right, "clicked");
      panel.unbind ();
      gtk_window_set_child (window, nullptr);
      const auto after = editor.current ();
      complete (source);
      if (editor.current () != after)
        g_error ("late callback");
    };
  {
    bound_image photo (store, import_source (store, events, old), events);
    edit_photo (photo, true);
  }
  std::filesystem::remove (old);
  {
    bound_image photo (store, version, events);
    edit_photo (photo, false);
  }
  gtk_window_destroy (window);
  bound_image reopened (store, version, events);
  const auto &editor = reopened.document.editor;
  const auto saved
      = editor.current ()->stack.front ().params.as<colormapping_settings> ();
  if (saved.source != source || saved.target != target || saved.dominance != 0
      || saved.equalization != 100)
    return 1;
  const auto preset = load_preset (store, "colormapping", "source");
  const auto changed = apply_preset (*editor.current (), id, preset);
  if (!changed
      || (**changed).stack.front ().params.as<colormapping_settings> ()
             != saved)
    return 2;
}
