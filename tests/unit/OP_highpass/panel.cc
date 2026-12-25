/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/libs/modulegroups.hpp"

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
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  if (actions.send (editor.id (),
                    add_instance{ { id, defaults ("highpass") } })
      != action_result::changed)
    return 1;
  const auto read = [&]
    {
      return std::get<operation_values> (
          editor.current ()->stack.front ().params);
    };
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, GTK_WIDGET (host));
  GtkWidget *sharpness;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    sharpness = panels.control (id);
    auto *contrast = gtk_widget_get_next_sibling (sharpness);
    const char *label
        = "contrast boost (%)"; // GTK makes a format of a literal
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (bauhaus::track (contrast)),
        GTK_ACCESSIBLE_PROPERTY_LABEL, label);
    gtk_spin_button_set_value (bauhaus::entry (sharpness), 17.25);
    gtk_spin_button_set_value (bauhaus::entry (contrast), 82.75);
    auto *reset
        = gtk_widget_get_last_child (gtk_widget_get_first_child (sharpness));
    g_signal_emit_by_name (reset, "clicked");
    if (read ().get ("sharpness") != 50 || read ().get ("contrast") != 82.75f)
      return 3;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || read ().get ("sharpness") != 17.25f
        || gtk_spin_button_get_value (bauhaus::entry (sharpness)) != 17.25
        || gtk_spin_button_get_value (bauhaus::entry (contrast)) != 82.75)
      return 4;
    const std::array keys{ operation_shortcut{ GDK_KEY_h, GDK_ALT_MASK, id,
                                               "highpass", "contrast", 1 } };
    if (!activate_shortcut (keys, GDK_KEY_h, GDK_ALT_MASK, editor, actions)
        || gtk_spin_button_get_value (bauhaus::entry (contrast)) != 83.75)
      return 5;
    g_object_ref (sharpness);
  }
  const auto before = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (sharpness), 100);
  g_object_unref (sharpness);
  gtk_window_destroy (window);
  if (editor.dragging () || editor.current () != before
      || !image->document.save (store, events))
    return 6;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *before)
    return 7;
}
