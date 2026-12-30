/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "session/jobs/library_jobs.hpp"
#include "session/prepare_import.h"
#include "tests/unit/AUTOMATE/fixture.h"
#include "tests/unit/support/edits.h"

using namespace dt;
using namespace dt::cases;
using ops::flip_settings;
using enum ops::orientation;

int
main ()
{
  profile paths;
  headless ();
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (1);
  automation::command_service service (store, events, workers);
  const auto file = paths.output / "camera.tif";
  write_chart (file, 6);
  const auto id
      = import_photos (store, events, std::array{ prepare_import (file) })
            .front ();
  const auto version = [&] { return find_version (store, id).value (); };
  const auto read = [&] { return read_document (store, id).root; };
  const auto rotate = [&] (ops::orientation turn)
    { rotate_photos (store, events, std::array{ version () }, turn); };
  const auto check_flip = [&] (ops::orientation expected,
                               std::string_view name, bool enabled = true)
    {
      const auto root = read ();
      const auto &item = step<flip_settings> (*root);
      check (item.enabled == enabled
             && item.params == flip_settings{ expected });
      check (!item.name_edited && item.name == name, item.name);
      return item.id;
    };

  const auto original = version ().head;
  rotate (automatic);
  check (version ().head == original && read ()->stack.empty ());
  rotate (right);
  const auto target = check_flip (half, "rotate by 180 degrees");
  const auto rotated = version ().head;
  const auto change = [&] (record fields)
    {
      fields.emplace ("instance", target.value);
      done (service.run ("change_edit",
                         { { "image", id.value },
                           { "changes", list{ std::move (fields) } } }));
    };
  const auto choose = [&] (const char *value)
    { change ({ { "fields", record{ { "orientation", value } } } }); };

  set_preset_naming (store, false);
  choose ("rotate by 180 degrees");
  check (version ().head == rotated);
  change ({ { "enabled", false } });
  check_flip (half, "rotate by 180 degrees", false);
  const auto disabled = version ().head;
  rotate (automatic);
  check (version ().head == disabled);
  choose ("no rotation");
  check_flip (upright, "", false);
  set_preset_naming (store, true);
  rotate (left);
  check_flip (upright, "no rotation");
  rotate (automatic);
  check_flip (automatic, "auto");
  choose ("flip vertically");
  check_flip (vertical, "flip vertically");
  rotate (right);
  check_flip (transpose, "");
  rotate (right);
  check_flip (horizontal, "flip horizontally");
  set_preset_naming (store, false);
  rotate (automatic);
  check_flip (automatic, "");
  const auto prior = load_owned_revision (store, *rotated);
  check (step<flip_settings> (*prior.root).name == "rotate by 180 degrees");
}
