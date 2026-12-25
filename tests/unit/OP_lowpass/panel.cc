/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <fstream>

using namespace dt;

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
  const instance_id id{ 2 };
  actions.send (editor.id (), add_instance{ { id, defaults ("lowpass") } });
  const auto values = [&]
    {
      return std::get<operation_values> (
          editor.current ()->stack.front ().params);
    };
  panel_context context{ editor, actions, events, {}, 0 };
  const auto def = std::ranges::find (
      editor_panels (), std::string_view ("lowpass"), &panel_definition::name);
  if (def == editor_panels ().end ())
    return 1;
  auto panel = def->build (context, id);
  auto quick = def->quick (context, id);
  g_object_ref_sink (quick.widget);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event))
            {
              panel.refresh (change->root->stack.front ());
              quick.refresh (change->root->stack.front ());
            }
        });
  auto *algorithm = GTK_DROP_DOWN (field_control (panel, "algorithm"));
  auto *order = GTK_DROP_DOWN (field_control (panel, "order"));
  auto *unbound = GTK_DROP_DOWN (field_control (panel, "unbound"));
  auto *presets = GTK_DROP_DOWN (gtk_widget_get_last_child (panel.widget));
  gtk_test_accessible_assert_role (algorithm, GTK_ACCESSIBLE_ROLE_COMBO_BOX);
  if (!gtk_widget_grab_focus (GTK_WIDGET (algorithm))
      || gtk_drop_down_get_selected (algorithm) != 0
      || !gtk_widget_get_sensitive (GTK_WIDGET (order))
      || gtk_drop_down_get_selected (unbound) != 1)
    return 2;
  auto slider = [&] (const char *key)
    { return bauhaus::entry (field_control (panel, key)); };
  gtk_spin_button_set_value (slider ("radius"), 23.5);
  gtk_spin_button_set_value (slider ("contrast"), -1.5);
  gtk_spin_button_set_value (slider ("brightness"), .25);
  gtk_spin_button_set_value (slider ("saturation"), -2.5);
  gtk_drop_down_set_selected (order, 2);
  gtk_drop_down_set_selected (unbound, 0);
  auto before = editor.current ();
  auto expected = values ();
  expected.fields.at ("algorithm") = 1;
  gtk_drop_down_set_selected (algorithm, 1);
  if (values () != expected || gtk_widget_get_sensitive (GTK_WIDGET (order))
      || gtk_spin_button_get_value (bauhaus::entry (quick.primary)) != 23.5)
    return 3;
  if (!doc.save (store, events)
      || *document_session::open (store, version).editor.current ()
             != *editor.current ())
    return 4;
  actions.send (editor.id (), undo{});
  if (before != editor.current ()
      || gtk_drop_down_get_selected (algorithm) != 0
      || !gtk_widget_get_sensitive (GTK_WIDGET (order))
      || gtk_drop_down_get_selected (order) != 2
      || gtk_drop_down_get_selected (unbound) != 0)
    return 5;
  for (auto key : { "radius", "contrast", "brightness", "saturation" })
    if (gtk_spin_button_get_value (slider (key)) != expected.get (key))
      return 6;
  const operation_shortcut key{ GDK_KEY_l, GDK_ALT_MASK, id,
                                "lowpass", "algorithm",  1 };
  if (!activate_shortcut ({ &key, 1 }, key.key, key.modifiers, editor, actions)
      || values () != expected)
    return 7;
  gtk_drop_down_set_selected (presets, 1);
  auto mask = defaults ("lowpass");
  mask.fields.at ("radius") = 50.f;
  mask.fields.at ("contrast") = -1.f;
  mask.fields.at ("saturation") = 0.f;
  if (values () != mask || gtk_drop_down_get_selected (presets) != 0)
    return 8;
  actions.send (editor.id (), undo{});
  auto *reset
      = gtk_widget_get_last_child (gtk_widget_get_first_child (panel.primary));
  g_signal_emit_by_name (reset, "clicked");
  if (values ().get ("radius") != 10)
    return 9;
  actions.send (editor.id (), undo{});
  connection.reset ();
  panel.unbind ();
  quick.unbind ();
  gtk_drop_down_set_selected (algorithm, 0);
  gtk_drop_down_set_selected (presets, 1);
  gtk_spin_button_set_value (bauhaus::entry (quick.primary), 100);
  if (values () != expected || editor.dragging ())
    return 10;
  gtk_window_destroy (window);
  g_object_unref (quick.widget);
}
