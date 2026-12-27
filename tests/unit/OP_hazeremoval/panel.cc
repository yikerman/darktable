/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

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
  const instance_id op{ 1 };
  actions.send (editor.id (),
                add_instance{ { op, defaults ("hazeremoval") } });
  auto panel = field_panel ({ editor, actions, events, {} }, op);
  auto *strength = panel.primary;
  auto *distance = gtk_widget_get_next_sibling (strength);
  auto *track = bauhaus::track (distance);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-hazeremoval");
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  gtk_widget_grab_focus (track);
  gtk_test_widget_wait_for_draw (track);
  gtk_test_accessible_assert_role (GTK_ACCESSIBLE (track),
                                   GTK_ACCESSIBLE_ROLE_SLIDER);
  const char *label = "distance";
  gtk_test_accessible_assert_property (GTK_ACCESSIBLE (track),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL, label);
  if (std::abs (gtk_spin_button_get_value (bauhaus::entry (distance)) - .2)
          > 1e-6
      || std::abs (gtk_spin_button_get_value (bauhaus::entry (strength)) - .2)
             > 1e-6
      || gtk_spin_button_get_digits (bauhaus::entry (distance)) != 3)
    return 1;

  int status;
  if (!g_spawn_command_line_sync ("xdotool search --onlyvisible --name "
                                  "^dt-hazeremoval$ windowfocus --sync "
                                  "key Return ctrl+a 0 period 7 3 5 Return",
                                  nullptr, nullptr, &status, nullptr)
      || status)
    return 2;
  const auto read = [&] { return editor.current ()->stack.front ().params; };
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (read ().get ("distance") != .735f
         && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (read ().get ("distance") != .735f || editor.dragging ())
    return 3;
  gtk_spin_button_set_value (bauhaus::entry (strength), -.37);
  bauhaus::reset (distance);
  if (read ().get ("distance") != .2f || read ().get ("strength") != -.37f)
    return 4;
  actions.send (editor.id (), undo{});
  panel.refresh (editor.current ()->stack.front ());
  if (std::abs (gtk_spin_button_get_value (bauhaus::entry (distance)) - .735)
      > 1e-6)
    return 5;
  const auto before = editor.current ();
  panel.unbind ();
  gtk_window_set_child (window, nullptr);
  panel = field_panel ({ editor, actions, events, {} }, op);
  gtk_window_set_child (window, panel.widget);
  distance = gtk_widget_get_next_sibling (panel.primary);
  if (std::abs (gtk_spin_button_get_value (bauhaus::entry (distance)) - .735)
      > 1e-6)
    return 6;
  panel.unbind ();
  gtk_spin_button_set_value (bauhaus::entry (distance), .1);
  gtk_window_destroy (window);
  if (editor.current () != before || !doc.save (store, events))
    return 6;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *before)
    return 7;
}
