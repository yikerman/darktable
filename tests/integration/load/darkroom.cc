/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

using namespace dt;
using namespace dt::cases;

int
main (int, char **argv)
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.raw", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  // keep the virtual pointer off thumbnail tooltips during view changes
  int status;
  check (g_spawn_command_line_sync ("xdotool mousemove 618 208", nullptr,
                                    nullptr, &status, nullptr)
         && !status);
  desktop d (app, paths.database);
  for (const auto name : { "hlrecovery.arw", "mire1.cr2" })
    std::filesystem::copy_file (std::filesystem::path (argv[1]) / name,
                                paths.output / name);
  import_files (
      d, { paths.output / "hlrecovery.arw", paths.output / "mire1.cr2" });
  wait ([&] { return !d.busy (); }, 25);
  check (d.browse ().size () == 2);
  const auto page = d.browse ().page (0, 2);
  for (const auto &row : page.rows)
    {
      check (d.open (row.id));
      wait ([&] { return !d.busy (); }, 30);
      const auto *editor = d.editor ();
      check (editor && editor->current () && editor->error ().empty ());
      const auto view = editor->view ();
      check (view && view->accepted ());
      const auto &frame = *view->accepted ();
      check (view->current (frame.id)
             && frame.request->closure.root->source == row.source
             && frame.frame->pixels.bounds ()
                    == frame.request->options.region);
    }
  check (d.show ("lighttable"));
}
