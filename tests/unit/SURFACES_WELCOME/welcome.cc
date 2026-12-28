/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/welcome.hpp"
#include "catalog/backup.h"
#include "catalog/edit_presets.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"

using namespace dt;
using namespace dt::cases;

static void
_welcome_pages (desk &d, GtkWindow *window, bool fresh)
{
  auto *dialog = GTK_WIDGET (window);
  check (gtk_window_get_modal (window)
         && gtk_window_get_transient_for (window) == d.window ());
  auto *next = button (dialog, "_next");
  auto *prev = button (dialog, "_prev");
  check (next && prev && !gtk_widget_get_sensitive (prev));
  check (gtk_window_get_focus (window) == next);
  check (gtk_accessible_get_accessible_role (GTK_ACCESSIBLE (window))
         == GTK_ACCESSIBLE_ROLE_DIALOG);
  auto *stack = GTK_STACK (
      find (dialog, [] (GtkWidget *w) { return GTK_IS_STACK (w); }));
  check (stack);
  const auto control = [&] (const char *name)
    {
      auto *label = find (
          gtk_stack_get_visible_child (stack),
          [name] (GtkWidget *w)
            {
              return GTK_IS_LABEL (w)
                     && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), name);
            });
      check (label);
      auto *target = gtk_label_get_mnemonic_widget (GTK_LABEL (label));
      check (target);
      return target;
    };
  click (dialog, "_next");
  auto *workflow_box
      = GTK_DROP_DOWN (control ("auto-apply pixel workflow defaults"));
  check (g_list_model_get_n_items (gtk_drop_down_get_model (workflow_box)) == 6
         && gtk_drop_down_get_selected (workflow_box) == (fresh ? 0 : 1));
  check (GTK_IS_DROP_DOWN (control ("device")));
  gtk_drop_down_set_selected (workflow_box, 1);
  check (workflow (d.store ()) == pixel_workflow::filmic);
  click (dialog, "_next");
  auto *folder = GTK_EDITABLE (control ("base filmroll's directory"));
  const char *pattern = "$(PICTURES_FOLDER)/Trip";
  check (!g_strcmp0 (gtk_editable_get_text (folder),
                     fresh ? "$(PICTURES_FOLDER)/Darktable" : pattern));
  gtk_editable_set_text (folder, pattern);
  click (dialog, "_prev");
  check (gtk_drop_down_get_selected (workflow_box) == 1);
  click (dialog, "_next");
  check (!g_strcmp0 (gtk_editable_get_text (folder), pattern));
  click (dialog, "_next");
  check (GTK_IS_DROP_DOWN (control ("back up the catalog")));
  click (dialog, "_next");
  auto *hover = GTK_CHECK_BUTTON (
      control ("prioritize the hovered image over the selected images"));
  check (bool (gtk_check_button_get_active (hover)) == fresh);
  gtk_check_button_set_active (hover, false);
  click (dialog, "_next");
  auto *scroll = GTK_CHECK_BUTTON (
      control ("mouse wheel scrolls modules side panel by default"));
  check (bool (gtk_check_button_get_active (scroll)) == !fresh);
  gtk_check_button_set_active (scroll, true);
  click (dialog, "_next");
  auto *theme = GTK_DROP_DOWN (control ("darktable theme"));
  check (g_list_model_get_n_items (gtk_drop_down_get_model (theme)) == 3
         && gtk_drop_down_get_selected (theme) == (fresh ? 0 : 1));
  gtk_drop_down_set_selected (theme, 1);
  check (d.settings ().text ("ui", "palette") == "1");
  const auto retained = gtk::hold (theme);
  if (fresh)
    gtk_window_close (window);
  else
    {
      click (dialog, "_next");
      check (!gtk_widget_get_sensitive (next)
             && gtk_widget_get_sensitive (prev));
      click (dialog, "_prev");
      check (gtk_widget_get_sensitive (next)
             && control ("darktable theme") == GTK_WIDGET (theme));
      click (dialog, "_close");
    }
  gtk_drop_down_set_selected (retained.get (), 0);
  check (d.settings ().text ("ui", "palette") == "1");
}

static void
_first_start (GtkApplication *app, const cases::profile &paths)
{
  const auto config = paths.config / "fresh.ini";
  const auto catalog = paths.home / "fresh" / "catalog.db";
  std::filesystem::create_directory (catalog.parent_path ());
  const auto welcome = [&] (bool fresh)
    {
      settings_store settings (config);
      check (settings.get (show_welcome_screen));
      desk d (app, { catalog, settings, desktop_parts () });
      wait ([&] { return !d.busy (); });
      auto *dialog = window ("welcome to darktable");
      check (dialog && !settings_store (config).get (show_welcome_screen));
      _welcome_pages (d, dialog, fresh);
      check (!window ("welcome to darktable"));
      check (list_backups (catalog).size () == 1);
    };
  welcome (true);
  {
    settings_store settings (config);
    {
      desk d (app, { catalog, settings, desktop_parts () });
      check (!window ("welcome to darktable"));
      d.run ("preferences");
      auto *form = GTK_WIDGET (window ("preferences"));
      check (form);
      auto *show = GTK_CHECK_BUTTON (
          find (form,
                [] (GtkWidget *w)
                  {
                    return GTK_IS_CHECK_BUTTON (w)
                           && !g_strcmp0 (gtk_check_button_get_label (
                                              GTK_CHECK_BUTTON (w)),
                                          "show welcome screen on next run");
                  }));
      check (show && !gtk_check_button_get_active (show));
      gtk_check_button_set_active (show, true);
      click (form, "apply");
      check (!window ("welcome to darktable"));
    }
    desk switched (
        app, { paths.database, settings, desktop_parts (), {}, {}, false });
    check (!window ("welcome to darktable")
           && settings.get (show_welcome_screen));
  }
  welcome (false);
  settings_store settings (config);
  desk next (app, { catalog, settings, desktop_parts () });
  check (!window ("welcome to darktable"));
}

int
main ()
{
  cases::profile paths;
  auto app = gtk::owned<GtkApplication> (gtk_application_new (
      "org.darktable.test.welcome", G_APPLICATION_NON_UNIQUE));
  check (
      g_application_register (G_APPLICATION (app.get ()), nullptr, nullptr));
  _first_start (app.get (), paths);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  check (!gtk_application_get_windows (app.get ()));
}
