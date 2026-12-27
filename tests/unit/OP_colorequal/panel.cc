/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorequal/panel.hpp"
#include "runtime/analysis.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    g_error ("unexpected color equalizer state at line %u", where.line ());
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto file = paths.output / "photo";
  std::ofstream (file) << "photo";
  const auto version = import_source (store, events, file);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 1 };
  const auto &spec = operation ("colorequal");
  actions.send (editor.id (), add_instance{ { id, defaults (spec.name) } });
  const auto initial = editor.current ();
  const auto definition = std::ranges::find (
      editor_panels (), std::string_view (spec.name), &panel_definition::name);
  _check (definition != editor_panels ().end ());
  auto canvas = gtk::hold (image_canvas (
      "image", std::make_shared<render_view> (editor.id (), view_id{ 1 })));
  settings_store preferences (paths.config / "settings");
  sample_receiver pending;
  panel_context context{
    .editor = editor,
    .actions = actions,
    .events = events,
    .facts = {},
    .pick_area =
        [&] (instance_id target, measurement_space space,
             sample_receiver callback)
      {
        _check (target == id && space == measurement_space::working);
        pending = std::move (callback);
      },
    .take_canvas = [&] (canvas_tool tool)
      { return claim_canvas (canvas.get (), std::move (tool)); },
    .preferences = &preferences
  };
  auto panel = definition->build (context, id);
  auto held = gtk::hold (panel.widget);
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event))
            panel.refresh (change->root->stack.front ());
        });
  const auto control
      = [&] (const char *key) { return field_control (panel, key); };
  for (const auto &f : spec.fields)
    _check (f.hidden || control (f.key));
  const auto shown = [&] ()
    {
      render_options options{};
      adjust_view (canvas.get (), options);
      return options.view;
    };
  auto *book = GTK_NOTEBOOK (gtk_widget_get_first_child (panel.widget));
  _check (gtk_notebook_get_n_pages (book) == 3
          && gtk_notebook_get_current_page (book) == 0);
  auto *graph = panel.primary;
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, panel.widget);
  gtk_window_set_default_size (window, 300, 350);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (graph);
  _check (gtk_widget_get_visible (control ("smoothing_hue")));
  auto *effect
      = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (control ("param_size")));
  auto *weight
      = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (control ("threshold")));
  gtk_toggle_button_set_active (effect, true);
  const auto check_view = [&] (int channel, bool weighting)
    {
      const auto v = present (shown ());
      const auto view
          = present (spec.view->parse (v.fields)).as<ops::colorequal_view> ();
      _check (v.id == id && view.channel == channel
              && view.weighting == weighting);
    };
  check_view (0, false);
  gtk_toggle_button_set_active (weight, true);
  for (int i = 0; i < 3; ++i)
    {
      gtk_notebook_set_current_page (book, i);
      check_view (i, true);
    }
  _check (!gtk_widget_get_visible (control ("smoothing_hue"))
          && editor.current () == initial);
  auto *filter = GTK_CHECK_BUTTON (
      gtk_widget_get_next_sibling (control ("smoothing_hue")));
  gtk_check_button_set_active (filter, false);
  _check (!shown () && !gtk_widget_get_visible (control ("threshold")));
  actions.send (editor.id (), undo{});
  _check (gtk_widget_get_visible (control ("threshold"))
          && editor.current () == initial);

  const auto click = [&] (const char *key)
    {
      g_signal_emit_by_name (gtk_widget_get_last_child (control (key)),
                             "clicked");
    };
  click ("white_level");
  _check (bool (pending));
  const picker_values sample{ {}, {}, { 2, 2, 2 } };
  pending (sample);
  _check (
      std::abs (editor.current ()->stack.front ().params.get ("white_level")
                - 1.081142f)
      < .001f);
  actions.send (editor.id (), undo{});
  ops::hue_receiver receive;
  ops::colorequal_picker (panel.widget,
                          [&] (bool area, ops::hue_receiver callback)
                            {
                              _check (!area);
                              receive = std::move (callback);
                            });
  click ("hue_shift");
  _check (bool (receive));
  receive (ops::colorequal_pick{ 0, .98f, .02f });
  _check (editor.current () == initial
          && !ops::colorequal_scroll (panel.widget, {}, 1));
  ops::colorequal_reading (panel.widget, true,
                           ops::colorequal_hsb{ .34906585f, .5f, .7f });
  _check (ops::colorequal_scroll (panel.widget, GDK_CONTROL_MASK, 1));
  const auto &updated = editor.current ()->stack.front ().params;
  _check (std::abs (updated.get ("bright_red") - .001f) < 1e-7f
          && updated.get ("bright_magenta") > 0
          && updated.get ("bright_cyan") == 0);
  actions.send (editor.id (), undo{});
  for (const auto &entry : spec.presets)
    {
      const auto p = preset (spec.name, entry);
      actions.send (editor.id (), replace_settings{ id, p });
      _check (editor.current ()->stack.front ().params == p
              && doc.save (store, events));
      _check (*document_session::open (store, version).editor.current ()
              == *editor.current ());
      actions.send (editor.id (), undo{});
      _check (editor.current () == initial);
    }

  auto *all = gtk_widget_observe_controllers (graph);
  GtkGestureDrag *drag = nullptr;
  for (guint i = 0; i < g_list_model_get_n_items (all); ++i)
    {
      auto *controller = g_list_model_get_item (all, i);
      if (GTK_IS_GESTURE_DRAG (controller)
          && gtk_gesture_single_get_button (GTK_GESTURE_SINGLE (controller))
                 == GDK_BUTTON_PRIMARY)
        drag = GTK_GESTURE_DRAG (controller);
      else
        g_object_unref (controller);
    }
  g_object_unref (all);
  _check (drag);
  const auto begin = [&] (double x, double y)
    { g_signal_emit_by_name (drag, "drag-begin", x, y); };
  const auto move
      = [&] (double y) { g_signal_emit_by_name (drag, "drag-update", 0., y); };
  const auto end
      = [&] (double y) { g_signal_emit_by_name (drag, "drag-end", 0., y); };
  begin (100., 198.);
  move (50.);
  end (50.);
  gtk_window_set_default_size (window, 420, 440);
  gtk_test_widget_wait_for_draw (graph);
  _check (gtk_widget_get_height (graph) == 250
          && gtk_widget_get_width (graph) > 350);
  const double green = gtk_widget_get_width (graph) * 3. / 8.;
  begin (green, 117.5);
  move (-10.);
  move (-56.75);
  end (-56.75);
  _check (
      std::abs (editor.current ()->stack.front ().params.get ("bright_green")
                - .5f)
      < 1e-6f);
  actions.send (editor.id (), undo{});
  _check (editor.current () == initial);
  gtk_spin_button_set_value (bauhaus::entry (control ("bright_magenta")), 50);
  _check (editor.current ()->stack.front ().params.get ("bright_magenta")
          == .5f);
  bauhaus::reset (control ("bright_magenta"));
  _check (editor.current ()->stack.front ().params == defaults (spec.name));
  const auto last = editor.current ();
  begin (green, 117.5);
  move (40.);
  _check (editor.current () != last);
  click ("white_level");
  panel.unbind ();
  pending (sample);
  receive ({});
  ops::colorequal_reading (panel.widget, true, ops::colorequal_hsb{});
  _check (!ops::colorequal_scroll (panel.widget, {}, 1)
          && editor.current () == last);
  g_object_unref (drag);
  gtk_window_destroy (window);
  preferences.save ();
  settings_store again (paths.config / "settings");
  context.preferences = &again;
  auto fresh = definition->build (context, id);
  auto reopened = gtk::hold (fresh.widget);
  _check (gtk_notebook_get_current_page (
              GTK_NOTEBOOK (gtk_widget_get_first_child (fresh.widget)))
          == 2);
  _check (
      gtk_drawing_area_get_content_height (GTK_DRAWING_AREA (fresh.primary))
      == 250);
  fresh.unbind ();
}
