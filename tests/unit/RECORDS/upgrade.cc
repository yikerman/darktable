/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/library.h"
#include "catalog/map_regions.h"
#include "catalog/photo_groups.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/UPGRADE/stored.h"

using namespace dt;
using cases::check;

static std::vector<std::string>
_schema (catalog_store &store)
{
  std::vector<std::string> result;
  statement rows (store, "SELECT type || name || coalesce(sql,'') FROM "
                         "sqlite_schema ORDER BY type,name");
  while (rows.step ())
    result.push_back (rows.text (0));
  return result;
}

int
main ()
{
  const cases::profile paths;
  cases::restore_dump (paths.database, "catalog-5.sql");
  // the original of the stored catalog is the letter a. a second one is
  // missing its edit
  const std::string a
      = "x'ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb'";
  cases::run_raw (
      paths.database,
      "INSERT INTO sources VALUES(zeroblob(32));"
      "INSERT INTO versions VALUES(2,"
          + a + ",1,0,2,0),(3," + a
          + ",1,1,1,1),(4,zeroblob(32),NULL,0,0,0),"
            "(5,zeroblob(32),NULL,0,0,0);"
            "DELETE FROM versions WHERE id=5;"
            "INSERT INTO source_metadata VALUES("
          + a
          + ",'width','60'),"
            "("
          + a
          + ",'title','typed'),"
            "("
          + a + ",'model','M 1'),(" + a
          + ",'gps','1,2');"
            "INSERT INTO version_metadata "
            "VALUES(1,'title','own'),(2,'gps',''),(2,'print_time','2026-01-"
            "02T03:04:05Z');"
            "INSERT INTO tags "
            "VALUES(1,'garden'),(2,'darktable|locations|sea|south'),(3,'"
            "darktable|printed|proof');"
            "INSERT INTO map_regions VALUES(2,1,'0,0 3,3');"
            "INSERT INTO version_tags VALUES(1,1),(1,2),(2,3),(3,1)");

  catalog_store store (paths.database);
  edit_events events;
  catalog_store fresh (paths.output / "fresh");
  check (_schema (store) == _schema (fresh));
  cases::check_groups (store);

  // the versions of an original stay together, as browsing showed them before
  const version_id first{ 1 }, second{ 2 }, removed{ 3 }, other{ 4 };
  check (read_place (store, first) == read_place (store, second)
         && read_place (store, first)->leader == first);
  check (!read_place (store, removed)
         && read_place (store, other)->leader == other);
  check (read_facts (store, first).rating == 4
         && read_facts (store, first).tags
                == std::set<std::string>{ "garden" });

  // the text a user typed leaves the facts of the camera, which are read again
  // on request
  const auto source = find_version (store, first)->source;
  check (read_metadata (store, source)
         == metadata_fields{
             { "full_width", "60" }, { "gps", "1,2" }, { "model", "M 1" } });
  check (effective_metadata (store, first).at ("title") == "own"
         && effective_metadata (store, second).at ("title") == "typed");
  check (!effective_metadata (store, second).contains ("gps"));

  // program state has left the tags
  check (list_tags (store).size () == 1);
  const auto regions = geo::regions (store);
  check (regions.size () == 1 && regions[0].value.name == "sea|south"
         && geo::photos_within (store, regions[0].id) == std::vector{ first });
  auto activity = read_activity (store, second);
  // date -u -d '2026-01-02 03:04:05' +%s
  check (activity.printed == activity_time (std::chrono::seconds (1767323045))
         && !activity.imported && !activity.edited);
  check (read_activity (store, first).edited
         && !read_activity (store, other).edited);
  check (!read_facts (store, second).metadata.contains ("print_time"));
  check (style_names (store) == std::vector<std::string>{ "look" }
         && preset_names (store, "exposure")
                == std::vector<std::string>{ "boost" });

  // identities given before the upgrade are not used again
  const auto copy = duplicate_version (store, events, first);
  check (copy.value > 5);
  const auto change
      = remove_versions (store, events, std::array{ first, second });
  check (read_place (store, copy)->leader == copy
         && undo_facts (store, events, change));
  cases::check_groups (store);
}
