/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <array>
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
  const auto initial = defaults ("shadhi");
  actions.send (editor.id (), add_instance{ { id, initial } });
  const auto &spec = operation ("shadhi");
  if (std::string_view (spec.label) != "shadows and highlights"
      || !spec.presets.empty ())
    return 1;
  const auto values = [&] { return editor.current ()->stack.front ().params; };
  panel_context context{ editor, actions, events, {}, 0 };
  const auto def = std::ranges::find (
      editor_panels (), std::string_view ("shadhi"), &panel_definition::name);
  if (def == editor_panels ().end ())
    return 2;
  auto panel = def->build (context, id);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event))
            panel.refresh (change->root->stack.front ());
        });
  constexpr std::array keys{ "shadows",          "highlights",
                             "whitepoint",       "shadhi_algo",
                             "radius",           "compress",
                             "shadows_ccorrect", "highlights_ccorrect" };
  auto *widget = panel.primary;
  for (const auto *key : keys)
    {
      if (!widget || widget != field_control (panel, key))
        return 3;
      widget = gtk_widget_get_next_sibling (widget);
    }
  if (widget)
    return 4;

  auto *algorithm = GTK_DROP_DOWN (field_control (panel, "shadhi_algo"));
  gtk_test_accessible_assert_role (algorithm, GTK_ACCESSIBLE_ROLE_COMBO_BOX);
  if (!gtk_widget_grab_focus (GTK_WIDGET (algorithm))
      || gtk_drop_down_get_selected (algorithm) != 1)
    return 5;
  const auto slider = [&] (const char *key)
    { return bauhaus::entry (field_control (panel, key)); };
  gtk_spin_button_set_value (slider ("shadows"), 70);
  gtk_spin_button_set_value (slider ("highlights"), -70);
  gtk_spin_button_set_value (slider ("whitepoint"), 3);
  gtk_spin_button_set_value (slider ("radius"), 6);
  gtk_spin_button_set_value (slider ("compress"), 20);
  gtk_spin_button_set_value (slider ("shadows_ccorrect"), 0);
  gtk_spin_button_set_value (slider ("highlights_ccorrect"), 0);
  auto expected = values ();
  expected.fields.at ("shadhi_algo") = 0;
  auto before = editor.current ();
  gtk_drop_down_set_selected (algorithm, 0);
  if (values () != expected || expected.get ("shadows") != 70
      || expected.get ("highlights") != -70 || expected.get ("whitepoint") != 3
      || expected.get ("radius") != 6 || expected.get ("compress") != 20
      || expected.get ("shadows_ccorrect") != 0
      || expected.get ("highlights_ccorrect") != 0)
    return 6;
  if (!doc.save (store, events)
      || *document_session::open (store, version).editor.current ()
             != *editor.current ())
    return 7;
  actions.send (editor.id (), undo{});
  if (before != editor.current ()
      || gtk_drop_down_get_selected (algorithm) != 1)
    return 8;
  bauhaus::reset (panel.primary);
  if (values ().get ("shadows") != initial.get ("shadows"))
    return 9;
  actions.send (editor.id (), undo{});
  auto *compress = slider ("compress");
  connection.reset ();
  panel.unbind ();
  gtk_drop_down_set_selected (algorithm, 0);
  gtk_spin_button_set_value (compress, 100);
  if (before != editor.current () || editor.dragging ())
    return 10;
  gtk_window_destroy (window);
}
