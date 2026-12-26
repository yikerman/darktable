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
  std::ofstream (path) << "original";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  const auto initial = defaults ("sharpen");
  if (actions.send (editor.id (), add_instance{ { id, initial } })
      != action_result::changed)
    return 1;
  const auto read = [&] { return editor.current ()->stack.front ().params; };
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-sharpen");
  gtk_window_set_child (window, GTK_WIDGET (host));
  GtkWidget *threshold;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    auto *radius = panels.control (id);
    auto *amount = gtk_widget_get_next_sibling (radius);
    threshold = gtk_widget_get_next_sibling (amount);
    const std::array controls{ radius, amount, threshold };
    const std::array labels{ "radius", "amount", "threshold" };
    for (std::size_t i = 0; i < controls.size (); ++i)
      {
        gtk_test_accessible_assert_property (
            GTK_ACCESSIBLE (bauhaus::track (controls[i])),
            GTK_ACCESSIBLE_PROPERTY_LABEL, labels[i]);
        auto *entry = bauhaus::entry (controls[i]);
        if (gtk_spin_button_get_digits (entry) != 3
            || gtk_spin_button_get_value (entry) != initial.get (labels[i]))
          return 3;
      }
    auto *track = bauhaus::track (threshold);
    gtk_widget_grab_focus (track);
    gtk_test_widget_wait_for_draw (track);
    int status;
    if (!g_spawn_command_line_sync ("xdotool search --onlyvisible --name "
                                    "^dt-sharpen$ windowfocus --sync "
                                    "key Return ctrl+a 2 period 1 2 5 Return",
                                    nullptr, nullptr, &status, nullptr)
        || status)
      return 4;
    const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
    while (read ().get ("threshold") != 2.125f
           && g_get_monotonic_time () < deadline)
      {
        while (g_main_context_iteration (nullptr, false))
          {
          }
        g_usleep (1000);
      }
    if (read ().get ("threshold") != 2.125f || editor.dragging ())
      return 5;
    gtk_spin_button_set_value (bauhaus::entry (radius), 12.125);
    gtk_spin_button_set_value (bauhaus::entry (amount), 1.125);
    bauhaus::reset (radius);
    if (read ().get ("radius") != 2 || read ().get ("amount") != 1.125f
        || read ().get ("threshold") != 2.125f)
      return 6;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || gtk_spin_button_get_value (bauhaus::entry (radius)) != 12.125)
      return 7;
    const auto adjusted = editor.current ();
    auto *menu = panels.menu (id);
    if (!menu
        || !gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", 1u)
        || read () != initial)
      return 8;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != adjusted || editor.dragging ())
      return 9;
    g_object_ref (threshold);
  }
  const auto before = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (threshold), 50);
  g_object_unref (threshold);
  gtk_window_destroy (window);
  if (editor.current () != before || !image->document.save (store, events))
    return 10;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *before)
    return 11;
}
