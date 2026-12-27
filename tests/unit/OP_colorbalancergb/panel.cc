/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorbalancergb/settings.h"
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
    g_error ("unexpected color balance state at line %u", where.line ());
}

static GtkColorDialogButton *
_first (const panel_content &panel)
{
  auto *book = GTK_NOTEBOOK (gtk_widget_get_first_child (panel.widget));
  _check (gtk_notebook_get_n_pages (book) == 3);
  auto *last = gtk_widget_get_last_child (gtk_notebook_get_nth_page (book, 2));
  auto *row = gtk_widget_get_prev_sibling (gtk_widget_get_prev_sibling (last));
  return GTK_COLOR_DIALOG_BUTTON (gtk_widget_get_last_child (row));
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
  const auto &spec = operation ("colorbalancergb");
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
    _check (control (f.key));
  const auto shown = [&] ()
    {
      render_options options{};
      adjust_view (canvas.get (), options);
      return options.view;
    };
  auto *swatch = _first (panel);
  const GdkRGBA red{ 1, 0, 0, 1 };
  gtk_color_dialog_button_set_rgba (swatch, &red);
  auto *size = gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (
      gtk_widget_get_parent (GTK_WIDGET (swatch))));
  gtk_spin_button_set_value (bauhaus::entry (size), 12);
  _check (editor.current () == initial && !shown ());
  int mask = 0;
  for (const char *key :
       { "shadows_weight", "mask_gray_fulcrum", "highlights_weight" })
    {
      auto *button
          = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (control (key)));
      gtk_toggle_button_set_active (button, true);
      const auto view = present (shown ());
      const auto x = present (spec.view->parse (view.fields))
                         .as<ops::colorbalancergb_view> ();
      _check (view.id == id && x.mask == ++mask && x.size == 12);
      _check (x.first == std::array{ 1.f, 0.f, 0.f }
              && editor.current () == initial);
    }
  _check (canvas_key (canvas.get (), GDK_KEY_Escape, {}) && !shown ());
  const auto pick = [&] (const char *key)
    {
      g_signal_emit_by_name (gtk_widget_get_last_child (control (key)),
                             "clicked");
      _check (bool (pending));
    };
  // CIE 2006 luminance of unit Rec.2020 white after CAT16 is 1.05785526
  const picker_values sample{ { .25, .125, .5 }, {}, { 2, 2, 2 } };
  for (const auto *key : { "global_H", "shadows_H", "highlights_H",
                           "midtones_H", "white_fulcrum", "gray_fulcrum" })
    {
      pick (key);
      pending (sample);
      const float value = editor.current ()->stack.front ().params.get (key);
      if (std::string_view (key) == "white_fulcrum")
        _check (std::abs (value - 1.081142f) < .001f);
      else if (std::string_view (key) == "gray_fulcrum")
        _check (std::abs (value - .1951944f) < .001f);
      else
        _check (std::abs (value - 108.2076f) < .002f);
      actions.send (editor.id (), undo{});
      _check (editor.current () == initial);
    }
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
  gtk_spin_button_set_value (bauhaus::entry (control ("contrast")), 25);
  _check (editor.current ()->stack.front ().params.get ("contrast") == .25f);
  bauhaus::reset (control ("contrast"));
  _check (editor.current ()->stack.front ().params == defaults (spec.name));
  const auto last = editor.current ();
  pick ("white_fulcrum");
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (
                                    control ("shadows_weight"))),
                                true);
  panel.unbind ();
  pending (sample);
  const GdkRGBA green{ 0, 1, 0, 1 };
  gtk_color_dialog_button_set_rgba (swatch, &green);
  _check (!shown () && editor.current () == last);
  preferences.save ();
  settings_store again (paths.config / "settings");
  context.preferences = &again;
  auto fresh = definition->build (context, id);
  auto reopened = gtk::hold (fresh.widget);
  _check (gdk_rgba_equal (gtk_color_dialog_button_get_rgba (_first (fresh)),
                          &red));
  _check (editor.current () == last);
  fresh.unbind ();
}
