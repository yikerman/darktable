/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

using namespace dt;
using namespace dt::cases;

namespace
{
bool
_visible (desk &d)
{
  auto *preview = d.editor ()->window (true);
  return preview && gtk_widget_get_visible (GTK_WIDGET (preview));
}

void
_open (desk &d)
{
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (d.browse ().page (0, 1).cell (0).id));
  wait ([&] { return d.editor () && !d.busy (); });
}

void
_return (desk &d, bool visible)
{
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  check (!window ("second preview"));
  check (d.show ("darkroom"));
  wait ([&] { return d.editor () && !d.busy (); });
  check (_visible (d) == visible);
}
}

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.second-session", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));

  const auto photo = paths.home / "photo.tif";
  const auto config = paths.config / "desktop-gtk4.ini";
  write_chart (photo);
  {
    desktop first (app, paths.database, config);
    import_files (first, { photo });
    _open (first);
    check (!_visible (first));
    check (first.run ("second_window") && _visible (first));
    _return (first, true);

    gtk_window_close (first.editor ()->window (true));
    check (!_visible (first));
    _return (first, false);

    check (first.run ("second_window") && _visible (first));
    check (first.run ("second_window") && !_visible (first));
    _return (first, false);

    check (first.run ("second_window") && _visible (first));
    check (first.run ("second_assessment"));
    {
      desktop other (app, paths.home / "other.db",
                     paths.config / "other-gtk4.ini");
      import_files (other, { photo });
      _open (other);
      check (!_visible (other) && _visible (first));
      check (other.run ("second_window") && _visible (other));
      check (other.run ("second_window") && !_visible (other));
    }
    _return (first, true);
    gtk_window_close (first.window ());
    wait ([&] { return !first.window (); });
  }
  {
    desktop reopened (app, paths.database, config);
    _open (reopened);
    check (!_visible (reopened));
    check (reopened.settings ().text ("second_window", "color_assessment")
           == "1");
    check (
        reopened.settings ().text ("second_window", "last_visible").empty ());
  }
  {
    settings_store old (config);
    old.set_text ("second_window", "last_visible", "1");
    old.final_save () ();
  }
  {
    desktop reopened (app, paths.database, config);
    _open (reopened);
    check (!_visible (reopened));
    check (reopened.run ("second_window") && _visible (reopened));
    check (reopened.run ("second_window") && !_visible (reopened));
    _return (reopened, false);
    check (reopened.settings ().text ("second_window", "last_visible") == "1");
  }
}
