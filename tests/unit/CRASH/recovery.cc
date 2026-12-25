/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/revision.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <csignal>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
namespace fs = std::filesystem;

static auto
_edit (const version_info &version, int number)
{
  const pinned_asset mask_data (
      std::vector<std::uint8_t> (4 * 1024 * 1024, number));
  revision_resources resources;
  resources.assets.emplace (mask_data.id (), mask_data);
  resources.originals.emplace (version.source, std::nullopt);
  edit image{};
  image.source = version.source;
  image.stack = { { instance_id{ 9 }, exposure_settings{ float (number) },
                    true, mask_id{ 3 } } };
  image.masks = { { mask_id{ 3 }, { instance_id{ 9 }, mask_data.id () } } };
  return std::pair{ cases::valid (image), resources };
}

static bool
_matches (catalog_store &store, version_id id, int number)
{
  const auto version = find_version (store, id).value ();
  const auto [expected, resources] = _edit (version, number);
  const auto saved = load_revision (store, version.head.value ());
  const auto facts = read_facts (store, id);
  return *saved.root == *expected
         && saved.resources.assets.contains (resources.assets.begin ()->first)
         && facts.rating == number && facts.tags.contains ("garden")
         && facts.metadata.at ("title") == "garden at dusk";
}

static bool
_interrupt (const fs::path &file, version_id id, bool commit)
{
  const auto child = fork ();
  if (child < 0)
    return false;
  if (child == 0)
    {
      catalog_store store (file);
      const auto version = find_version (store, id).value ();
      const auto [image, resources] = _edit (version, 2);
      catalog_write tx (store);
      if (!save_revision (tx, version, image, resources))
        _exit (1);
      statement (tx, "UPDATE versions SET rating=2 WHERE id=?", id.value)
          .run ();
      if (commit)
        tx.commit ();
      // bypass destructors while the connection still owns the write
      raise (SIGKILL);
      _exit (2);
    }
  int status;
  return waitpid (child, &status, 0) == child && WIFSIGNALED (status)
         && WTERMSIG (status) == SIGKILL;
}

int
main ()
{
  // use the build filesystem instead of a temporary RAM filesystem
  setenv ("TMPDIR", fs::current_path ().c_str (), 1);
  cases::profile paths;
  const auto original = paths.home / "original";
  std::ofstream (original) << "photograph";
  version_id a, b;
  edit_events events;
  {
    catalog_store store (paths.database);
    a = import_source (store, events, original);
    const auto version = find_version (store, a).value ();
    const auto [image, resources] = _edit (version, 1);
    if (!save_revision (store, events, version, image, resources))
      return 1;
    change_facts (store, events, std::array{ a },
                  { .rating = 1,
                    .tags = { { "garden", true } },
                    .metadata = { { "title", "garden at dusk" } } });
    b = duplicate_version (store, events, a);
  }
  const auto backup = paths.output / "snapshot";
  for (bool committed : { false, true })
    {
      if (!_interrupt (paths.database, a, committed))
        return 2;
      if (!committed && !fs::exists (paths.database.string () + "-journal"))
        return 3;
      catalog_store reopened (paths.database);
      if (!_matches (reopened, a, committed ? 2 : 1)
          || !_matches (reopened, b, 1))
        return 4;
      statement counts (
          reopened,
          "SELECT (SELECT count(*) FROM revisions), count(*) FROM assets");
      if (!counts.step () || counts.integer (0) != 1 + committed
          || counts.integer (1) != 1 + committed)
        return 5;
      if (committed)
        reopened.backup (backup);
    }

  int published = 0;
  auto watch = events.subscribe ([&] (const edit_event &) { ++published; });
  fs::permissions (paths.database, fs::perms::owner_read);
  try
    {
      catalog_store read_only (paths.database);
      change_facts (read_only, events, std::array{ a }, { .rating = 5 });
      return 6;
    }
  catch (const catalog_error &e)
    {
      if (e.code != SQLITE_READONLY)
        throw;
    }
  if (published)
    return 7;

  fs::remove (original);
  const auto elsewhere = paths.home / "separate-profile";
  fs::create_directory (elsewhere);
  const auto db = elsewhere / "catalog";
  catalog_store::restore (backup, db);
  catalog_store restored (db);
  if (!_matches (restored, a, 2) || !_matches (restored, b, 1)
      || find_version (restored, a)->source
             != find_version (restored, b)->source)
    return 8;
}
