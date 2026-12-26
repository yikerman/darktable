/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// a portable document from anywhere: imported whole, or refused without a
// trace in the catalog

#include "catalog/portable.h"
#include "catalog/catalog_schema/sql.h"
#include "ir/edit_events.h"
#include "tests/fuzz/fuzz.hpp"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;

static std::array<std::int64_t, 4>
_counts (catalog_store &store)
{
  statement row (store, "SELECT (SELECT count(*) FROM versions),"
                        "(SELECT count(*) FROM revisions),"
                        "(SELECT count(*) FROM sources),"
                        "(SELECT count(*) FROM assets)");
  row.step ();
  return { row.integer (0), row.integer (1), row.integer (2),
           row.integer (3) };
}

void
fuzz (std::span<const std::uint8_t> bytes)
{
  static const cases::profile paths;
  static catalog_store store (paths.database);
  static edit_events events;
  const auto path = paths.output / "document";
  std::ofstream (path, std::ios::binary)
      .write (reinterpret_cast<const char *> (bytes.data ()),
              std::streamsize (bytes.size ()));

  const auto before = _counts (store);
  try
    {
      const auto added = import_portable (store, events, path);
      const auto after = _counts (store);
      require (after[0] == before[0] + 1 && after[1] > before[1]);
      // the copy is complete, so it can be passed on
      const auto copy = paths.output / "copy";
      export_portable (copy, store, added.version,
                       portable_originals::reference);
      std::filesystem::remove (copy);
    }
  catch (const std::invalid_argument &)
    {
      require (_counts (store) == before);
    }
  catch (const catalog_error &)
    {
      require (_counts (store) == before);
    }
}
