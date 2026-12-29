/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/edit_presets.h"
#include "ops/exposure/settings.h"
#include "tests/unit/AUTOMATE/fixture.h"
#include "tests/unit/support/edits.h"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  headless ();
  profile paths;
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (1);
  automation::command_service service (store, events, workers);
  partial_settings preset{ exposure_settings{ 2 }, { "ev" }, false };
  save_preset (store, "flash", preset, {}, { .automatic = true });
  const auto add = [&] (const char *name, int orientation)
    {
      const auto file = paths.output / name;
      write_chart (file, orientation);
      const auto imported = done (service.run (
          "import_images", { { "paths", list{ file.string () } } }));
      return version_id{ integer (at (at (imported.body, "images"), 0)) };
    };
  const auto verify = [&] (version_id id, std::string_view name, bool authored)
    {
      const auto root = read_document (store, id).root;
      const auto &item = step<exposure_settings> (*root);
      check (item.name == name && item.name_edited == authored);
      check (!item.enabled && item.params.get ("ev") == 2);
      check (!read_activity (store, id).edited);
    };
  const auto id = add ("chart.tif", 1);
  check (count_values (store, {}, collection_property::history)
             .at ("auto applied")
         == 1);
  const auto reset = [&]
    {
      done (service.run ("reset_history", { { "images", list{ id.value } } }));
    };
  verify (id, "flash", false);
  set_preset_naming (store, false);
  verify (id, "flash", false);
  reset ();
  verify (id, "", false);
  verify (add ("off.tif", 2), "", false);
  preset.edited_name = "sky";
  save_preset (store, "flash", preset, {}, { .automatic = true }, "flash");
  verify (id, "", false);
  reset ();
  verify (id, "sky", true);
  verify (add ("authored.tif", 3), "sky", true);
  set_preset_naming (store, true);
  reset ();
  verify (id, "sky", true);

  const std::string limit (4096, 'x');
  const auto longer = limit + 'y';
  preset.edited_name.clear ();
  save_preset (store, limit, preset, {}, { .automatic = true }, "flash");
  reset ();
  verify (id, limit, false);
  const auto padded = " " + limit + " ";
  save_preset (store, padded, preset, {}, { .automatic = true }, limit);
  reset ();
  verify (id, limit, false);
  save_preset (store, longer, preset, {}, { .automatic = true }, padded);
  reset ();
  verify (id, "", false);
  verify (add ("other.tif", 4), "", false);
  check (automatic_preset (store, "exposure", {})->name == longer);
  preset.edited_name = "sky";
  save_preset (store, longer, preset, {}, { .automatic = true }, longer);
  reset ();
  verify (id, "sky", true);
}
