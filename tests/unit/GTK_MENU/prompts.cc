/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/gtk_x11.h"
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
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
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

  int result = 0;
  menu = popup_menu (
      anchor,
      { { "literal | command", [&] { result = 1; } },
        { "same", [&] { result = 2; }, false, true, { "group", "a" } },
        { "same", [&] { result = 3; }, true, false, { "group", "b" } },
        { "other", [&] { result = 4; }, false, false, { "group", "a" } },
        { "same", [&] { result = 5; }, false, true, { "group" } } });
  auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (menu));
  if (g_menu_model_get_n_items (model) != 3
      || !_label (GTK_WIDGET (menu), "literal | command"))
    return 20;
  g_autoptr (GMenuModel) section
      = g_menu_model_get_item_link (model, 1, G_MENU_LINK_SECTION);
  g_autoptr (GMenuModel) group
      = g_menu_model_get_item_link (section, 0, G_MENU_LINK_SUBMENU);
  if (!group || g_menu_model_get_n_items (group) != 2)
    return 21;
  g_autoptr (GMenuModel) a
      = g_menu_model_get_item_link (group, 0, G_MENU_LINK_SUBMENU);
  g_autoptr (GMenuModel) b
      = g_menu_model_get_item_link (group, 1, G_MENU_LINK_SUBMENU);
  if (!a || !b || g_menu_model_get_n_items (a) != 2
      || g_menu_model_get_n_items (b) != 1)
    return 22;
  g_autoptr (GVariant) index = g_menu_model_get_item_attribute_value (
      b, 0, G_MENU_ATTRIBUTE_TARGET, G_VARIANT_TYPE_UINT32);
  if (!index || g_variant_get_uint32 (index) != 2
      || !gtk_widget_activate_action_variant (GTK_WIDGET (menu),
                                              "prompt.select", index)
      || result != 3 || gtk_window_get_focus (window) != anchor)
    return 23;

  menu = popup_menu (
      anchor, { { "apply", [&] { ++result; }, false, false, { "a_b" } } });
  if (!_label (GTK_WIDGET (menu), "a_b"))
    return 24;
  gtk_test_widget_wait_for_draw (GTK_WIDGET (menu));
  _send ("xdotool key Right Return");
  _wait ([&] { return result == 4; }, "nested keyboard activation");
  if (gtk_window_get_focus (window) != anchor)
    return 25;

  menu = popup_menu (
      anchor, { { "never", [&] { ++result; }, false, false, { "more" } } });
  gtk_test_widget_wait_for_draw (GTK_WIDGET (menu));
  _send ("xdotool key Right Escape Escape");
  _wait ([&] { return gtk_window_get_focus (window) == anchor; },
         "nested keyboard dismissal");
  if (result != 4)
    return 26;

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
