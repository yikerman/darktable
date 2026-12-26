/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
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
  const instance_id id{ 1 };
  actions.send (editor.id (), add_instance{ { id, defaults ("colorize") } });
  std::function<void (std::array<float, 3>)> sample;
  panel_context context{ editor,
                         actions,
                         events,
                         {},
                         0,
                         [&] (instance_id target, auto deliver)
                           {
                             if (target == id)
                               sample = std::move (deliver);
                           } };
  const auto definition
      = std::ranges::find (editor_panels (), std::string_view ("colorize"),
                           &panel_definition::name);
  if (definition == editor_panels ().end ())
    return 1;
  auto panel = definition->build (context, id);
  auto quick = definition->quick (context, id);
  g_object_ref_sink (panel.widget);
  g_object_ref_sink (quick.widget);
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event))
            {
              panel.refresh (change->root->stack.front ());
              quick.refresh (change->root->stack.front ());
            }
        });

  auto *hue = panel.primary;
  auto *sat = field_control (panel, "saturation");
  auto *lightness = gtk_widget_get_next_sibling (sat);
  auto *mix = gtk_widget_get_next_sibling (lightness);
  const auto check_text = [] (GtkWidget *slider, const char *expected)
    {
      gtk_test_accessible_assert_property (bauhaus::track (slider),
                                           GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT,
                                           expected);
    };
  for (auto *slider : { hue, quick.primary })
    {
      gtk_test_accessible_assert_property (
          bauhaus::track (slider), GTK_ACCESSIBLE_PROPERTY_LABEL, "hue");
      check_text (slider, "0.00°");
    }
  check_text (sat, "50%");
  for (auto *slider : { lightness, mix })
    check_text (slider, "50.00%");
  auto *button = gtk_widget_get_last_child (hue);
  if (!GTK_IS_BUTTON (button) || gtk_widget_get_next_sibling (mix))
    return 11;
  gtk_spin_button_set_value (bauhaus::entry (hue), 180);
  auto values = [&] { return editor.current ()->stack.front ().params; };
  if (values ().get ("hue") != .5f
      || gtk_spin_button_get_value (bauhaus::entry (quick.primary)) != 180)
    return 2;
  gtk_spin_button_set_value (bauhaus::entry (sat), 80);
  gtk_spin_button_set_value (bauhaus::entry (lightness), 40);
  gtk_spin_button_set_value (bauhaus::entry (mix), 87);
  if (values ().get ("saturation") != .8f)
    return 3;
  const auto before = editor.current ();
  g_signal_emit_by_name (button, "clicked");
  if (!sample)
    return 4;
  sample ({ .6f, .5f, .2f });
  if (std::abs (values ().get ("hue") - .125f) > 1e-5f
      || std::abs (values ().get ("saturation") - .5f) > 1e-5f
      || values ().get ("lightness") != 40
      || values ().get ("source_mix") != 87
      || std::abs (gtk_spin_button_get_value (bauhaus::entry (hue)) - 45)
             > .001)
    return 5;
  const auto after = editor.current ();
  actions.send (editor.id (), undo{});
  sample ({ 1, 0, 0 });
  if (editor.current () != before)
    return 6;
  actions.send (editor.id (), redo{});
  if (editor.current () != after || !doc.save (store, events))
    return 7;
  if (*document_session::open (store, version).editor.current () != *after)
    return 8;

  bauhaus::reset (hue);
  if (values ().get ("hue") != 0 || values ().get ("source_mix") != 87)
    return 9;
  g_signal_emit_by_name (button, "clicked");
  const auto detached = editor.current ();
  connection.reset ();
  quick.unbind ();
  panel.unbind ();
  gtk_spin_button_set_value (bauhaus::entry (hue), 270);
  g_object_unref (quick.widget);
  g_object_unref (panel.widget);
  sample ({ 0, 0, 1 });
  if (editor.current () != detached)
    return 10;
}
