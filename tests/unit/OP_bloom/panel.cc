/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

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
  actions.send (editor.id (), add_instance{ { op, defaults ("bloom") } });
  auto panel = field_panel ({ editor, actions, events, {} }, op);
  auto *size = panel.primary;
  auto *threshold = gtk_widget_get_next_sibling (size);
  auto *strength = gtk_widget_get_next_sibling (threshold);
  auto *track = bauhaus::track (threshold);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-bloom");
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  gtk_widget_grab_focus (track);
  gtk_test_widget_wait_for_draw (track);
  gtk_test_accessible_assert_role (GTK_ACCESSIBLE (track),
                                   GTK_ACCESSIBLE_ROLE_SLIDER);
  const char *label = "threshold (%)"; // GTK makes a format of a literal
  gtk_test_accessible_assert_property (GTK_ACCESSIBLE (track),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL, label);
  if (gtk_spin_button_get_value (bauhaus::entry (size)) != 20
      || gtk_spin_button_get_value (bauhaus::entry (threshold)) != 90
      || gtk_spin_button_get_value (bauhaus::entry (strength)) != 25)
    return 1;

  int status;
  if (!g_spawn_command_line_sync (
          "xdotool search --onlyvisible --name ^dt-bloom$ windowfocus --sync "
          "key Return ctrl+a 7 3 period 2 5 Return",
          nullptr, nullptr, &status, nullptr)
      || status)
    return 2;
  const auto read = [&]
    {
      return std::get<operation_values> (
          editor.current ()->stack.front ().params);
    };
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (read ().get ("threshold") != 73.25f
         && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (read ().get ("threshold") != 73.25f || editor.dragging ())
    return 3;
  gtk_spin_button_set_value (bauhaus::entry (size), 37);
  auto *reset
      = gtk_widget_get_last_child (gtk_widget_get_first_child (threshold));
  g_signal_emit_by_name (reset, "clicked");
  if (read ().get ("threshold") != 90 || read ().get ("size") != 37)
    return 4;
  actions.send (editor.id (), undo{});
  panel.refresh (editor.current ()->stack.front ());
  if (gtk_spin_button_get_value (bauhaus::entry (threshold)) != 73.25)
    return 5;
  const auto before = editor.current ();
  panel.unbind ();
  gtk_spin_button_set_value (bauhaus::entry (threshold), 10);
  gtk_window_destroy (window);
  if (editor.current () != before || !doc.save (store, events))
    return 6;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *before)
    return 7;
}
