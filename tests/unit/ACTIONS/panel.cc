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

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.actions", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  auto first = paths.home / "first.tif", second = paths.output / "second.tif";
  write_chart (first, 1);
  write_chart (second, 2);
  import_files (d, { first, second });
  wait ([&] { return !d.busy (); });
  auto &b = d.browse ();
  const auto page = b.page (0, 2);
  const auto a = page.cell (0).id, z = page.cell (1).id;
  const auto select
      = [&] (version_id id) { check (b.select ({ b.generation (), id })); };
  const auto facts
      = [&] (version_id id) { return read_facts (d.store (), id); };
  const auto before = facts (z);
  const auto start = g_get_monotonic_time ();
  select (a);
  check (d.run ("rate/4"));
  select (z);
  check (d.run ("rate/5"));
  g_print ("two ratings in %lld us\n",
           static_cast<long long> (g_get_monotonic_time () - start));
  check (facts (z).rating == 5 && facts (a).rating == 4);
  check (d.shortcut (GDK_KEY_z, GDK_CONTROL_MASK) && facts (z) == before
         && facts (a).rating == 4);
  check (d.shortcut (GDK_KEY_y, GDK_CONTROL_MASK) && facts (z).rating == 5);
  select (a);
  check (d.run ("rate/reject") && d.run ("rate/2"));
  check (d.run ("catalog/undo") && facts (a).rejected
         && facts (a).rating == 4);
  check (d.run ("catalog/undo") && !facts (a).rejected
         && facts (a).rating == 4);
  check (d.run ("label/2") && !d.history ().can_redo ());
  check (d.run ("catalog/undo") && facts (a).labels.empty ());
  wait ([&] { return !d.busy (); });
}
