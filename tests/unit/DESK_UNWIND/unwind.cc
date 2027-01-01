/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"

#include <array>
#include <memory>
#include <sqlite3.h>
#include <stdexcept>
#include <string_view>
#include <vector>

using namespace dt;
using namespace dt::cases;

static void
_startup (GtkApplication *app, const profile &paths)
{
  settings_store settings (paths.config / "desk.ini");
  part probe;
  const std::array parts{ &probe };
  const desk::options options{ paths.database, settings, parts };
  gtk::weak<GtkWindow> window;
  auto added
      = gtk::connect (app, "window-added",
                      [&] (GtkApplication *, GtkWindow *w) { window = w; });

  // take the lock after catalog open, before the first collection read
  sqlite3 *writer = nullptr;
  probe.settings
      = { { "lock",
            "lock",
            {},
            [&] (desk &d)
              {
                check (window.get () == d.window ());
                check (sqlite3_open_v2 (paths.database.c_str (), &writer,
                                        SQLITE_OPEN_READWRITE, nullptr)
                       == SQLITE_OK);
                check (sqlite3_exec (writer, "BEGIN EXCLUSIVE", nullptr,
                                     nullptr, nullptr)
                       == SQLITE_OK);
              } } };
  try
    {
      desk d (app, options);
      check (false);
    }
  catch (const catalog_error &error)
    {
      check (writer && error.busy ());
      check (sqlite3_close (writer) == SQLITE_OK);
    }
  check (!window && !gtk_application_get_windows (app));

  // a service failure is reported in the working desk
  probe = { .start = [] (desk &) -> std::shared_ptr<void>
              { throw std::runtime_error ("service unavailable"); } };
  desk retry (app, options);
  check (window.get () == retry.window ()
         && posted (retry, "service unavailable"));
  check (gtk_widget_get_mapped (GTK_WIDGET (retry.window ())));

  // a failed second desk must leave the working one alone, even if GTK
  // still holds the new window and its input target
  gtk::owned<GtkWindow> retained;
  gtk::owned<GtkWidget> root;
  std::vector<std::string_view> released;
  const auto owner = [&] (std::string_view name)
    {
      return std::shared_ptr<void> (nullptr, [&, name] (void *)
                                      { released.push_back (name); });
    };
  const auto panel = [&] (desk &)
    { return panel_instance{ gtk_label_new ("panel"), owner ("panel") }; };
  const auto view = [&] (desk &)
    { return view_instance{ gtk_label_new ("view"), owner ("view") }; };
  const part failing{
    .panels = { { "panel", "panel", {}, panel_side::left, 0, panel } },
    .views = { { "test", "test", 0,
                 [&] (desk &d, view_spec::enter enter) -> bool
                   {
                     check (enter (view));
                     retained = gtk::hold (d.window ());
                     root = gtk::hold (gtk_window_get_child (d.window ()));
                     throw std::runtime_error ("view setup failed");
                   } } }
  };
  const std::array broken{ &failing };
  try
    {
      desk d (app, { paths.home / "other.db", settings, broken });
      check (false);
    }
  catch (const std::runtime_error &error)
    {
      check (std::string_view (error.what ()) == "view setup failed");
    }
  check (released == std::vector<std::string_view>{ "panel", "view" });
  check (retained && window.get () == retained.get ());
  check (!gtk_window_get_application (retained.get ())
         && !gtk_window_get_child (retained.get ()));
  g_autoptr (GListModel) controllers
      = gtk_widget_observe_controllers (root.get ());
  check (!g_list_model_get_n_items (controllers));
  auto *windows = gtk_application_get_windows (app);
  check (windows && windows->data == retry.window () && !windows->next);
  gtk_window_close (retry.window ());
  check (!retry.window () && !gtk_application_get_windows (app));
}

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.unwind", G_APPLICATION_NON_UNIQUE);
  bool done = false;
  auto start = gtk::connect (app, "activate",
                             [&]
                               {
                                 _startup (app, paths);
                                 done = true;
                               });
  check (!g_application_run (G_APPLICATION (app), 0, nullptr) && done);
}
