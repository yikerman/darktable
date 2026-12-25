/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/libs/modulegroups.hpp"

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
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  if (actions.send (editor.id (),
                    add_instance{ { id, defaults ("bilateral") } })
      != action_result::changed)
    return 1;
  const auto initial = editor.current ();
  const auto read = [&]
    {
      return std::get<operation_values> (
          editor.current ()->stack.front ().params);
    };
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, GTK_WIDGET (host));
  GtkWidget *red;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    auto *radius = panels.control (id);
    red = gtk_widget_get_next_sibling (radius);
    auto *green = gtk_widget_get_next_sibling (red);
    auto *blue = gtk_widget_get_next_sibling (green);
    auto *entry = bauhaus::entry (red);
    gtk_test_widget_wait_for_draw (GTK_WIDGET (entry));
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (bauhaus::track (red)),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL, "red");
    if (gtk_spin_button_get_digits (entry) != 4
        || !gtk_widget_grab_focus (GTK_WIDGET (entry)))
      return 3;
    gtk_editable_set_text (GTK_EDITABLE (entry), "0.2875");
    gtk_spin_button_update (entry);
    if (read ().get ("red") != .2875f || editor.dragging ())
      return 4;
    gtk_spin_button_set_value (bauhaus::entry (radius), 42.25);
    gtk_spin_button_set_value (bauhaus::entry (blue), .0011);
    gtk_spin_button_set_value (bauhaus::entry (green), .0425);
    const auto changed = editor.current ();
    auto *reset
        = gtk_widget_get_last_child (gtk_widget_get_first_child (green));
    g_signal_emit_by_name (reset, "clicked");
    const auto p = read ();
    if (p.get ("green") != .005f || p.get ("red") != .2875f
        || p.get ("blue") != .0011f || p.get ("radius") != 42.25f)
      return 5;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != changed
        || float (gtk_spin_button_get_value (bauhaus::entry (green)))
               != .0425f)
      return 6;
    if (!panels.reset (id) || *editor.current () != *initial
        || actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != changed)
      return 7;
    g_object_ref (red);
  }
  const auto saved = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (red), .25);
  g_object_unref (red);
  gtk_window_destroy (window);
  if (saved != editor.current () || !image->document.save (store, events))
    return 8;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *saved)
    return 9;
}
