/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/library.h"
#include "catalog/photo_groups.h"
#include "catalog/portable.h"
#include "catalog/retention.h"
#include "catalog/variables.hpp"
#include "tests/unit/CAMERA/device.h"
#include "tests/unit/RECORDS/state.h"

#include <algorithm>

using namespace dt;
using namespace dt::camera;
using namespace dt::camera::test;
using cases::check;

namespace
{
constexpr std::int64_t time_on_card = (std::int64_t{ 1 } << 32) + 117;
const card_file remote{ { "/DCIM", "private.ppm" }, time_on_card };

void
_imports (const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  auto source = std::make_shared<state> ();
  session shots (where, simulated (source).connect (where, {}));
  const auto receive = [&] (const card_file &file, int color)
    {
      source->image
          = [color] (const object &, bool) { return swatch (color); };
      download_batch batch{ { .metadata
                              = { { "preserved_filename", "public" } },
                              .copy_to = paths.output,
                              .filename = "renamed.ppm" } };
      return shots.receive (store, file, batch, {});
    };

  const auto first = receive (remote, 1);
  const auto id = first.version.value ();
  check (first.path == paths.output / "renamed.ppm");
  check (known_camera_file (store, "private.ppm", time_on_card));
  check (!known_camera_file (store, "private.ppm", 117)
         && !known_camera_file (store, "PRIVATE.ppm", time_on_card)
         && !known_camera_file (store, "renamed.ppm", time_on_card));
  const auto output = capture_output_variables (store, id);
  check (output.metadata.at ("preserved_filename") == "public");
  check (std::ranges::none_of (
      output.metadata, [] (const auto &field)
        { return field.second.contains ("private.ppm"); }));
  const auto document = paths.output / "document";
  export_portable (document, store, id, portable_originals::reference);
  auto package = catalog_store::snapshot (document);
  check (!statement (package, "SELECT 1 FROM camera_imports").step ());

  const card_file other{ { "/A", "other.ppm" }, 117 };
  change_facts (
      store, events, std::array{ id },
      { .rating = 4,
        .metadata = { { "preserved_filename", "" },
                      { "title", "other.ppm-1970:01:01 00:01:57" } } });
  const auto before = read_item (store, id);
  check (!receive (other, 1).version);
  check (known_camera_file (store, "private.ppm", time_on_card)
         && !known_camera_file (store, "other.ppm", 117));

  const auto failed
      = [&] (const card_file &file, int color, std::string_view reason)
    {
      try
        {
          receive (file, color);
        }
      catch (const std::runtime_error &e)
        {
          check (std::string_view (e.what ()).contains (reason));
          return;
        }
      check (false);
    };
  {
    catalog_write tx (store);
    statement (tx, "CREATE TEMP TRIGGER refuse AFTER INSERT ON camera_imports"
                   " WHEN NEW.basename='blocked.ppm'"
                   " BEGIN SELECT RAISE(ABORT,'receipt unavailable'); END")
        .run ();
    tx.commit ();
  }
  failed ({ { "/B", "blocked.ppm" }, 42 }, 5, "receipt unavailable");
  check (source_versions (store, swatch (5).id ()).empty ()
         && !known_camera_file (store, "blocked.ppm", 42));

  // a reader allows the transfer and the writes, then blocks the commit
  std::filesystem::rename (first.path, paths.home / "offline.ppm");
  {
    auto reader = catalog_store::read_only (paths.database);
    statement held (reader, "SELECT 1 FROM versions");
    check (held.step ());
    failed (other, 1, "database is locked");
  }
  check (pinned_source::read (first.path) == swatch (1));
  check (known_camera_file (store, "private.ppm", time_on_card)
         && !known_camera_file (store, "other.ppm", 117));

  std::filesystem::rename (first.path, paths.home / "unregistered.ppm");
  check (receive (other, 1).version == id);
  const auto after = read_item (store, id);
  check (after.version.head == before.version.head
         && after.facts == before.facts);
  check (!known_camera_file (store, "private.ppm", time_on_card)
         && known_camera_file (store, "other.ppm", 117));

  // matching hints cannot identify content or transfer to a virtual copy
  const auto copy = duplicate_version (store, events, id);
  const auto another = receive (other, 2).version.value ();
  check (another != id && another != copy);
  check (remove_version (store, events, id));
  check (known_camera_file (store, "other.ppm", 117));
  const auto removed = remove_versions (store, events, std::array{ another });
  check (!known_camera_file (store, "other.ppm", 117));
  check (undo_facts (store, events, removed));
  check (known_camera_file (store, "other.ppm", 117));
  check (remove_version (store, events, another));

  check (receive ({ { "/B", "unknown.ppm" } }, 3).version.has_value ());
  check (receive ({ { "/B", "zero.ppm" }, 0 }, 4).version.has_value ());
}
}

int
main ()
{
  cases::profile paths;
  _imports (paths);
  check (collect_unreachable (paths.database, {}).versions == 2);
  auto store = catalog_store::read_only (paths.database);
  check (!statement (store, "SELECT 1 FROM camera_imports").step ());
  check (!statement (store, "PRAGMA foreign_key_check").step ());
}
