/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/export_batch.h"
#include "tests/unit/COPY_ORIGINAL/fixture.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"

#include <format>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.original", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  desktop d (app, paths.database);
  auto idle = [&] { wait ([&] { return !d.busy (); }, 15); };
  idle ();
  const auto file = paths.home / "a.tif", layer = paths.home / "b.tif";
  const auto id = layered_photo (d.store (), d.events (), file, layer);
  const auto source = pinned_source::read (file).value ();
  fs::rename (layer, paths.home / "away");
  auto copy = default_export (export_format::copy);
  copy.pattern = (paths.output / "$(FILE_NAME)").string ();
  const auto saved = encode_export (copy);
  save_setting (d.store (), "export", "original", saved);
  d.settings ().set_text ("plugins/lighttable/export", "current", saved);
  idle ();
  check (d.browse ().select ({ d.browse ().generation (), id }));
  check (d.run ("export"));
  idle ();
  check (pinned_source::read (paths.output / "a.tif") == source);
  const auto command
      = std::format ("'{}' --export '{}' {} --preset original", DT_CLI_PATH,
                     paths.database.string (), id.value);
  int status;
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && status == 0);
  check (pinned_source::read (paths.output / "a_01.tif") == source);
}
