/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/AUTOMATE/fixture.h"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  cases::profile paths;
  headless ();
  const auto from = paths.home / "a.tif", copy = paths.output / "z.tif",
             moved = paths.output / "other.tif";
  write_chart (from);
  catalog_store store (paths.database);
  edit_events events;
  const auto first
      = import_photos (store, events, std::array{ prepare_import (from) })
            .front ();
  const auto source = find_version (store, first)->source;
  const auto intent
      = plan_file_op (store, source, file_operation::copy, from, copy,
                      file_purpose::file, std::array{ first });
  check (execute_file_op (store, events, intent) == file_state::complete);
  const auto id = location_versions (store, copy).at (0).value;
  work_queue queue;
  automation::command_service service (store, events, queue);
  const auto image
      = done (service.run ("get_image", { { "image", id } })).body;
  check (text (at (image, "path")) == copy);
  done (service.run ("move_file",
                     { { "image", id }, { "to", moved.string () } }));
  check (std::filesystem::exists (from) && std::filesystem::exists (moved)
         && !std::filesystem::exists (copy));
  check (version_location (store, first) == from
         && version_location (store, { id }) == moved);
  done (service.run ("export_images", { { "images", list{ id } },
                                        { "format", "pfm" },
                                        { "pattern", "{name}" } }));
  check (std::filesystem::exists (paths.output / "darktable_exported"
                                  / "other.pfm"));
  check (!std::filesystem::exists (paths.home / "darktable_exported"));
}
