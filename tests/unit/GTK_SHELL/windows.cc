/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/workspace.hpp"
#include <memory>

using namespace dt;

int
main ()
{
  auto *app = gtk_application_new ("org.darktable.test.shell",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  auto *main = open_window (app, "editor");
  auto *proof = open_window (app, "proof");
  auto editor = show_workspace (main, gtk_drawing_area_new ());
  auto second = show_workspace (proof, gtk_drawing_area_new ());
  second.show_sidebar (second.left, false);
  second.show_sidebar (second.right, false);
  auto *panel = gtk_button_new_with_label ("exposure");
  gtk_box_append (editor.right, panel);
  gtk_window_present (proof);
  gtk_window_present (main);
  bool ready = false;
  next_frame (editor.center, [&] { ready = true; });
  while (!ready)
    g_main_context_iteration (nullptr, true);
  if (g_list_length (gtk_application_get_windows (app)) != 2)
    return 2;
  gtk_widget_grab_focus (panel);
  move_panel (panel, editor.left);
  if (gtk_window_get_focus (main) != panel
      || gtk_widget_get_parent (panel) != GTK_WIDGET (editor.left))
    return 3;
  editor.show_sidebar (editor.left, false);
  if (gtk_window_get_focus (main) != editor.center
      || gtk_widget_is_visible (panel))
    return 4;
  editor.show_sidebar (editor.left, true);
  if (!gtk_widget_is_visible (panel))
    return 5;

  bool late = false;
  auto captured = std::make_shared<int> (1);
  std::weak_ptr<int> lifetime = captured;
  next_frame (editor.center, [&, captured] { late = true; });
  next_frame (second.center, [&, captured] { late = true; });
  captured.reset ();
  gtk_window_destroy (proof);
  auto replaced = show_workspace (main, gtk_drawing_area_new ());
  ready = false;
  next_frame (replaced.center, [&] { ready = true; });
  while (!ready)
    g_main_context_iteration (nullptr, true);
  if (late || !lifetime.expired ()
      || gtk_window_get_focus (main) != replaced.center)
    return 6;
  gtk_window_destroy (main);
  if (gtk_application_get_windows (app))
    return 7;
  g_object_unref (app);
}
