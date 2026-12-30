/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"

using namespace dt;
using namespace dt::cases;

static void
_replay (GtkApplication *app, const profile &paths, const char *scenario,
         bool present, bool tether)
{
  const auto home = paths.home / scenario;
  std::filesystem::create_directory (home);
  auto source = std::make_shared<camera::test::state> ();
  auto provider = camera::test::simulated (source);
  std::atomic_int scans = 0;
  provider.detect = [&] (std::stop_token)
    {
      ++scans;
      return present ? std::vector{ camera::test::where }
                     : std::vector<camera::address>{};
    };
  const auto devices = handoff_part ({}, provider);
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  settings_store config (home / "desktop-gtk4.ini");
  config.override ("ui/welcomed=1");
  config.override ("ui/collapse_help_shown=1");
  config.override ("backup/days=0");

  desk d (app, { home / "catalog.db", config, parts });
  int activations = 0;
  auto action
      = d.actions ().add ({ "test/camera-focus",
                            "camera focus",
                            [&] (const action_call &) { ++activations; },
                            {},
                            { { GDK_KEY_F8 } } });
  auto *window = GTK_WIDGET (d.window ());
  wait ([&] { return !d.busy (); });
  check (d.panels ().reveal ("import"));
  auto ready = [&] (const char *label)
    {
      auto *button_widget = button (window, label);
      return button_widget && gtk_widget_is_sensitive (button_widget);
    };
  auto activate = [&] (const char *label)
    {
      wait ([&] { return ready (label); });
      auto *control = button (window, label);
      check (gtk_widget_grab_focus (control));
      send ("windowfocus --sync key Return");
      wait ([&] { return gtk_window_get_focus (d.window ()) == nullptr; });
    };

  activate ("detect cameras");
  if (present)
    {
      activate ("mount camera");
      wait ([&] { return ready ("tethered shoot"); });
    }
  else
    {
      wait ([&] { return posted (d, "no camera detected"); });
      send ("key Tab");
      wait ([&] { return d.alone_shown (); });
      send ("key Tab");
      wait ([&] { return !d.alone_shown (); });
      check (!gtk_window_get_focus (d.window ()));
      send ("key t");
      wait ([&] { return posted (d, "not connected or not mounted"); });
      check (d.view () == "lighttable");
    }
  check (scans == 1 && source->opened == int (present));
  check (!gtk_window_get_focus (d.window ()));

  send ("key F8");
  wait ([&] { return activations == 1; });
  check (!gtk_window_get_focus (d.window ()));

  if (tether)
    {
      send ("key t");
      wait ([&] { return d.view () == "tethering"; });
      check (d.panels ().reveal ("camera") && d.panels ().reveal ("session"));
      wait ([&] { return ready ("capture"); });
      auto *editor = find (d.panels ().widget ("session"),
                           [] (GtkWidget *w)
                             {
                               return GTK_IS_ENTRY (w)
                                      && gtk_widget_get_mapped (w)
                                      && gtk_widget_is_sensitive (w);
                             });
      check (editor && gtk_widget_grab_focus (editor));
      gtk_editable_set_text (GTK_EDITABLE (editor), "");
      auto *focus = gtk_window_get_focus (d.window ());
      send ("key t v w");
      wait (
          [&]
            {
              return std::string_view (
                         gtk_editable_get_text (GTK_EDITABLE (editor)))
                     == "tvw";
            });
      send ("key ctrl+q F8");
      run_for (0.1);
      check (d.window () && gtk_window_get_focus (d.window ()) == focus
             && activations == 1 && !source->finder && source->zoom == 1);

      auto *capture = button (window, "capture");
      check (capture && gtk_widget_grab_focus (capture));
      focus = gtk_window_get_focus (d.window ());
      auto *dialog = GTK_WINDOW (gtk_window_new ());
      gtk_window_set_title (dialog, "camera focus dialog");
      gtk_window_set_transient_for (dialog, d.window ());
      gtk_window_set_modal (dialog, true);
      auto *entry = gtk_entry_new ();
      gtk_window_set_child (dialog, entry);
      gtk_window_present (dialog);
      check (gtk_widget_grab_focus (entry));
      send ("search --onlyvisible --name '^camera focus dialog$' windowfocus "
            "--sync key t ctrl+q");
      wait (
          [&]
            {
              return std::string_view (
                         gtk_editable_get_text (GTK_EDITABLE (entry)))
                     == "t";
            });
      check (d.window () && gtk_window_get_modal (dialog));
      gtk_window_destroy (dialog);
      check (gtk_window_get_focus (d.window ()) == focus);
      send ("windowfocus --sync key F8");
      wait ([&] { return activations == 2; });
    }
  send ("key ctrl+q");
  wait ([&] { return !d.window (); });
  check (source->closed == int (present) && source->clicks == 0);
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.camera_focus", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _replay (app, paths, "absent", false, false);
  _replay (app, paths, "mount-quit", true, false);
  _replay (app, paths, "mount-t", true, true);
}
