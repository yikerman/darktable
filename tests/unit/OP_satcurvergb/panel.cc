/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/satcurvergb/settings.h"
#include "runtime/analysis.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    g_error ("unexpected saturation curve state at line %u", where.line ());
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
  const auto &spec = operation (satcurvergb_settings::name);
  const auto send = [&] (edit_command command)
    { return actions.send (editor.id (), std::move (command)); };
  send (add_instance{ { id, defaults (spec.name) } });
  const auto initial = editor.current ();
  const auto definition = std::ranges::find (
      editor_panels (), std::string_view (spec.name), &panel_definition::name);
  _check (definition != editor_panels ().end ());
  auto canvas = gtk::hold (image_canvas (
      "image", std::make_shared<render_view> (editor.id (), view_id{ 1 })));
  settings_store preferences (paths.config / "settings");
  observation_receiver pending;
  measurement_request request{};
  panel_context context{
    .editor = editor,
    .actions = actions,
    .events = events,
    .facts = {},
    .sample =
        [&] (measurement_request q, sample_extent extent,
             observation_receiver callback)
      {
        _check (q.through == id && q.before
                && q.space == measurement_space::working
                && extent == sample_extent::point);
        request = q;
        pending = std::move (callback);
        return [&] { std::exchange (pending, {}) (nullptr); };
      },
    .take_canvas = [&] (canvas_tool tool)
      { return claim_canvas (canvas.get (), std::move (tool)); },
    .preferences = &preferences
  };
  auto panel = definition->build (context, id);
  const auto window = gtk::hold (gtk_window_new ());
  gtk_window_set_child (GTK_WINDOW (window.get ()), panel.widget);
  gtk_window_present (GTK_WINDOW (window.get ()));
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event))
            panel.refresh (change->root->stack.front ());
        });
  auto *tabs = GTK_NOTEBOOK (gtk_widget_get_first_child (panel.widget));
  _check (gtk_notebook_get_n_pages (tabs) == 2);
  gtk_notebook_set_current_page (tabs, 1);
  auto *section = GTK_EXPANDER (gtk_widget_get_last_child (panel.widget));
  _check (!gtk_expander_get_expanded (section));
  gtk_expander_set_expanded (section, true);
  auto *filter = GTK_CHECK_BUTTON (
      gtk_widget_get_first_child (gtk_expander_get_child (section)));
  auto *width = field_control (panel, "gf_protect_width");
  auto *center = field_control (panel, "gf_protect_center");
  const auto settings
      = [&] { return present (context.find<satcurvergb_settings> (id)); };
  const auto sensitive = [&] (bool expected)
    {
      for (auto *key : { "gf_radius", "gf_feathering", "gf_protect_center",
                         "gf_protect_width", "noise_protection" })
        _check (bool (gtk_widget_is_sensitive (field_control (panel, key)))
                == expected);
    };
  sensitive (false);
  gtk_check_button_set_active (filter, true);
  sensitive (true);
  gtk_spin_button_set_value (bauhaus::entry (center), 22.5);
  gtk_spin_button_set_value (bauhaus::entry (width), 17);
  _check (settings ().gf_protect_center == .225f
          && settings ().gf_protect_width == .17f);
  gtk_check_button_set_active (filter, false);
  sensitive (false);
  _check (!settings ().use_guided_filter
          && settings ().gf_protect_width == .17f);
  gtk_check_button_set_active (filter, true);
  sensitive (true);
  auto legacy = settings ();
  legacy.formula = saturation_formula::jzazbz;
  send (replace_settings{ id, legacy });
  _check (!gtk_widget_is_sensitive (GTK_WIDGET (filter))
          && settings ().use_guided_filter);
  sensitive (false);
  _check (doc.save (store, events));
  _check (*document_session::open (store, version).editor.current ()
          == *editor.current ());
  send (undo{});
  sensitive (true);
  _check (settings ().gf_protect_width == .17f
          && settings ().gf_protect_center == .225f);
  const auto authored = editor.current ();
  auto *row = gtk_widget_get_prev_sibling (GTK_WIDGET (section));
  auto *picker = gtk_widget_get_first_child (row);
  auto *mask = GTK_TOGGLE_BUTTON (gtk_widget_get_next_sibling (picker));
  const auto shown = [&]
    {
      render_options options{};
      adjust_view (canvas.get (), options);
      return options.view;
    };
  gtk_toggle_button_set_active (mask, true);
  _check (present (shown ()).id == id && editor.current () == authored);
  _check (canvas_key (canvas.get (), GDK_KEY_Escape, {}) && !shown ());
  g_signal_emit_by_name (picker, "clicked");
  const observation picked{ request,
                            { color_model::rgb, channel_role::alpha },
                            {},
                            picker_values{ { .4, .2, .1 }, {}, { 1, 0, 0 } } };
  std::exchange (pending, {}) (&picked);
  auto values = std::make_shared<std::uint32_t[]> (4 * scope_counts::bins);
  values[4 * 43] = 200;
  const scope_counts scope{ 1, values };
  panel.input_histogram (&scope);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  panel.input_histogram (nullptr);
  _check (editor.current () == authored);
  send (replace_settings{ id, defaults (spec.name) });
  panel.reset ();
  _check (*editor.current () == *initial);
  const auto reset = editor.current ();
  for (const auto &choice : spec.presets)
    {
      const auto p = preset (spec.name, choice);
      if (p == defaults (spec.name))
        continue;
      send (replace_settings{ id, p });
      _check (editor.current ()->stack.front ().params == p
              && doc.save (store, events));
      _check (*document_session::open (store, version).editor.current ()
              == *editor.current ());
      send (undo{});
      _check (editor.current () == reset);
    }
  g_signal_emit_by_name (picker, "clicked");
  const auto late = pending;
  panel.unbind ();
  _check (!pending);
  late (&picked);
  panel.input_histogram (&scope);
  gtk_check_button_set_active (filter, true);
  _check (!shown () && editor.current () == reset);
  preferences.save ();
  settings_store again (paths.config / "settings");
  context.preferences = &again;
  auto fresh = definition->build (context, id);
  auto held = gtk::hold (fresh.widget);
  _check (gtk_expander_get_expanded (
      GTK_EXPANDER (gtk_widget_get_last_child (fresh.widget))));
  fresh.unbind ();
  gtk_window_destroy (GTK_WINDOW (window.get ()));
}
