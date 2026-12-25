/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/workspace.hpp"

#include <fstream>
#include <memory>

using namespace dt;

static void
_wait (auto ready, const char *what)
{
  const auto end = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timed out waiting for %s", what);
}

static GtkWindow *
_dialog (GtkWindow *parent)
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *window = GTK_WINDOW (g_list_model_get_item (windows, i));
      const bool match
          = window != parent && gtk_widget_get_mapped (GTK_WIDGET (window));
      g_object_unref (window);
      if (match)
        return window;
    }
  return nullptr;
}

static GtkWidget *
_label (GtkWidget *widget, const std::string &text)
{
  if (GTK_IS_LABEL (widget) && text == gtk_label_get_text (GTK_LABEL (widget)))
    return widget;
  for (auto *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = _label (child, text))
      return found;
  return nullptr;
}

static void
_send (const char *command)
{
  int status;
  if (!g_spawn_command_line_sync (command, nullptr, nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", command);
}

int
main ()
{
  std::unique_ptr<char, decltype (&g_free)> private_dir (
      g_dir_make_tmp ("choose-XXXXXX", nullptr), g_free);
  if (!private_dir)
    return 12;
  const auto file_home = std::filesystem::path (private_dir.get ());
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.menus",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  auto *window = open_window (app, "dt-menus");
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  auto *anchor = gtk_button_new_with_label ("actions");
  gtk_box_append (box, anchor);
  gtk_window_set_child (window, GTK_WIDGET (box));
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (anchor);
  _send ("xdotool search --onlyvisible --name ^dt-menus$ windowfocus --sync");
  _wait ([&] { return gtk_window_is_active (window); }, "parent focus");

  int target = 41, changed = 0;
  auto *menu = popup_menu (
      anchor, { { "style_one__2", [&, target] { changed += target; } } });
  g_object_ref (menu);
  if (!_label (GTK_WIDGET (menu), "style_one__2"))
    return 2;
  ++target;
  gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate", "u", 0);
  gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate", "u", 0);
  if (changed != 41 || gtk_widget_get_parent (GTK_WIDGET (menu))
      || gtk_window_get_focus (window) != anchor)
    return 3;
  g_object_unref (menu);

  auto *choice = popup_menu (anchor, { { "never", [&] { ++changed; } } });
  gtk_popover_popdown (choice);
  _wait ([&] { return gtk_window_get_focus (window) == anchor; },
         "keyboard focus after dismissal");
  if (changed != 41)
    return 4;

  menu = popup_menu (anchor, { { "style", [&] { ++changed; } } });
  gtk_widget_activate (gtk_window_get_focus (window));
  _wait ([&] { return changed == 42; }, "menu activation");

  int dismissed = 0;
  ask (anchor, "open session?", { { "accept", [&] { ++changed; } } },
       [&] { ++dismissed; });
  if (changed != 42 || dismissed)
    return 5;
  _wait ([&] { return _dialog (window); }, "startup prompt");
  gtk_window_close (_dialog (window));
  _wait ([&] { return dismissed == 1; }, "dismissed response");
  if (changed != 42 || gtk_window_get_focus (window) != anchor)
    return 6;

  ask (anchor, "replace the selected item?",
       { { "replace", [&, target] { changed += target; } } });
  ++target;
  _wait ([&] { return _dialog (window); }, "confirmation");
  auto *label = _label (GTK_WIDGET (_dialog (window)), "replace");
  if (!label)
    return 7;
  auto *button = gtk_widget_get_ancestor (label, GTK_TYPE_BUTTON);
  g_signal_emit_by_name (button, "clicked");
  _wait ([&] { return changed == 84; }, "confirmed response");

  int completed = 0;
  choose_files (anchor, file_choice::open_many, "import",
                [&] (file_reply reply)
                  {
                    if (!reply.paths.empty () || !reply.error.empty ())
                      g_error ("unexpected selection");
                    ++completed;
                  });
  _wait ([&] { return _dialog (window); }, "file chooser");
  gtk_window_close (_dialog (window));
  _wait ([&] { return completed == 1; }, "file cancellation");

  choose_files (anchor, file_choice::folder, "directory",
                [&] (file_reply) { ++completed; });
  _wait ([&] { return _dialog (window); }, "directory chooser");
  cancel_dialog (anchor);
  _wait ([&] { return !_dialog (window); }, "chooser cancellation");
  if (completed != 1)
    return 8;

  const auto file = file_home / "from_camera.tif";
  std::ofstream (file) << "example";
  bool received = false;
  choose_files (
      anchor, file_choice::open, "choose",
      [&] (file_reply reply)
        {
          received
              = reply.error.empty () && reply.paths == std::vector{ file };
        },
      file);
  _wait (
      [&]
        {
          auto *picker = _dialog (window);
          auto *accept
              = picker ? gtk_window_get_default_widget (picker) : nullptr;
          return accept && gtk_widget_is_sensitive (accept);
        },
      "initial file selection");
  gtk_widget_activate (gtk_window_get_default_widget (_dialog (window)));
  _wait ([&] { return received; }, "file response");

  auto *temporary = gtk_button_new_with_label ("style");
  gtk_box_append (box, temporary);
  gtk_test_widget_wait_for_draw (temporary);
  popup_menu (temporary, { { "deleted", [&] { ++changed; } } });
  gtk_box_remove (box, temporary);
  if (changed != 84)
    return 9;

  auto held = std::make_shared<int> ();
  std::weak_ptr<int> weak = held;
  choose_files (anchor, file_choice::save, "export",
                [&, held] (file_reply) { ++completed; });
  held.reset ();
  _wait ([&] { return _dialog (window); }, "export chooser");
  if (weak.expired ())
    return 10;
  gtk_window_destroy (window);
  _wait ([&] { return weak.expired () && !_dialog (nullptr); },
         "pending response teardown");
  if (completed != 1 || changed != 84)
    return 11;
  g_object_unref (app);
  std::filesystem::remove (file);
  std::filesystem::remove (file_home);
}
