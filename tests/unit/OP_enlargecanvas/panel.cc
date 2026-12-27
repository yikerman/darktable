/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/enlargecanvas/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <fstream>
#include <source_location>

using namespace dt;
using ops::canvas_color, ops::enlargecanvas_settings;

static void
_check (bool valid, std::source_location at = std::source_location::current ())
{
  if (!valid)
    g_error ("failed at %s:%u", at.file_name (), at.line ());
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 1 };
  _check (actions.send (editor.id (),
                        add_instance{ { id, enlargecanvas_settings{} } })
          == action_result::changed);
  const auto state = [&] { return editor.current ()->stack.front ().params; };
  const auto def = std::ranges::find (editor_panels (),
                                      std::string_view ("enlargecanvas"),
                                      &panel_definition::name);
  _check (def != editor_panels ().end ());
  const panel_context context{ editor, actions, events, {}, 0 };
  auto panel = def->build (context, id);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *live = std::get_if<live_edit> (&event))
            panel.refresh (live->root->stack.front ());
        });

  const auto control = [&] (const char *key)
    {
      auto *widget = field_control (panel, key);
      _check (widget);
      return widget;
    };
  const auto slider
      = [&] (const char *key) { return bauhaus::entry (control (key)); };
  auto *color = GTK_DROP_DOWN (control ("color"));
  gtk_test_accessible_assert_role (color, GTK_ACCESSIBLE_ROLE_COMBO_BOX);
  _check (gtk_widget_grab_focus (GTK_WIDGET (color)));
  _check (gtk_drop_down_get_selected (color) == 0);
  for (const auto &[key, value] : { std::pair{ "percent_left", 13.25 },
                                    { "percent_right", 33.5 },
                                    { "percent_bottom", 10.75 } })
    {
      auto *field = control (key);
      _check (bauhaus::visible_limits (field).suffix == "%");
      _check (gtk_spin_button_get_digits (slider (key)) == 2);
      gtk_spin_button_set_value (slider (key), value);
    }

  const auto before_top = editor.current ();
  gtk_spin_button_set_value (slider ("percent_top"), 21.5);
  const auto undo_once = [&]
    {
      _check (actions.send (editor.id (), undo{}) == action_result::changed);
    };
  undo_once ();
  _check (editor.current () == before_top);
  for (const auto &[key, value] : { std::pair{ "percent_left", 13.25 },
                                    { "percent_right", 33.5 },
                                    { "percent_top", 0. },
                                    { "percent_bottom", 10.75 } })
    _check (state ().get (key) == value
            && gtk_spin_button_get_value (slider (key)) == value);
  gtk_spin_button_set_value (slider ("percent_top"), 21.5);
  for (auto i : { 1, 2, 3, 4, 0, 2 })
    {
      gtk_drop_down_set_selected (color, i);
      _check (state ().get<int> ("color") == i);
    }
  const auto expected = operation_values (
      enlargecanvas_settings{ 13.25, 33.5, 21.5, 10.75, canvas_color::blue });
  _check (state () == expected);
  constexpr auto left_text = "13.25%";
  gtk_test_accessible_assert_property (
      bauhaus::track (control ("percent_left")),
      GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, left_text);
  gtk_test_accessible_assert_property (color, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "color");
  bauhaus::reset (control ("percent_left"));
  _check (state ().get ("percent_left") == 0
          && gtk_spin_button_get_value (slider ("percent_left")) == 0);
  undo_once ();
  _check (state () == expected);
  _check (actions.send (editor.id (),
                        replace_settings{ id, def->defaults (context, id) })
          == action_result::changed);
  _check (state () == defaults ("enlargecanvas")
          && gtk_drop_down_get_selected (color) == 0);
  for (const auto *key :
       { "percent_left", "percent_right", "percent_top", "percent_bottom" })
    _check (gtk_spin_button_get_value (slider (key)) == 0);
  undo_once ();
  _check (state () == expected);
  _check (doc.save (store, events));
  auto reopened = document_session::open (store, version);
  _check (*reopened.editor.current () == *editor.current ());
  _check (reopened.editor.current ()->stack.front ().params == expected);

  auto *stale_slider = slider ("percent_top");
  connection.reset ();
  panel.unbind ();
  gtk_spin_button_set_value (stale_slider, 65);
  gtk_drop_down_set_selected (color, 0);
  _check (state () == expected && !editor.dragging ());
  gtk_window_destroy (window);
}
