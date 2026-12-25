/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "catalog/catalog_source.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <vector>

using namespace dt;
namespace fs = std::filesystem;

static bool
_rejected (auto action)
{
  try
    {
      action ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  const cases::profile paths;
  catalog_store store (paths.database), observer (paths.database);
  const auto original = paths.output / "image.raw";
  const auto moved = paths.output / "renamed.raw";
  const auto occupied = paths.output / "other.raw";
  const auto cache = paths.cache / "backup.raw";
  std::ofstream (original) << "camera";
  std::ofstream (occupied) << "other";

  edit_events events;
  std::vector<std::vector<version_id>> changes;
  auto listener = events.subscribe (
      [&] (const edit_event &event)
        {
          // an independent writer must be able to enter before any
          // notification
          catalog_write write (observer);
          changes.push_back (std::get<catalog_change> (event).versions);
        });

  const auto a = import_source (store, events, original);
  const auto source = pinned_source::read (original)->id ();
  const auto first = find_version (observer, a);
  if (!first || first->source != source || first->head || changes.size () != 1
      || changes.front () != std::vector{ a })
    return 1;
  if (import_source (store, events, paths.output / "." / "image.raw") != a
      || changes.size () != 1)
    return 2;

  {
    catalog_write tx (store);
    statement (tx, "INSERT INTO revisions(source,edit) VALUES(?,x'01')",
               source.bytes)
        .run ();
    statement (tx, "UPDATE versions SET head=1,rating=4 WHERE id=?", a.value)
        .run ();
    statement (tx, "INSERT INTO tags(name) VALUES('rain')").run ();
    statement (tx, "INSERT INTO version_tags VALUES(?,1)", a.value).run ();
    statement (tx, "INSERT INTO version_labels VALUES(?,3)", a.value).run ();
    statement (tx, "INSERT INTO version_metadata VALUES(?,'title','mist')",
               a.value)
        .run ();
    tx.commit ();
  }

  fs::rename (original, moved);
  const auto b = duplicate_version (store, events, a);
  const auto c = duplicate_version (store, events, b, false);
  const auto second = find_version (observer, b);
  const auto third = find_version (observer, c);
  if (a == b || b == c || !second || !third || second->source != source
      || third->source != source || second->head != revision_id{ 1 }
      || third->head)
    return 3;
  if (std::get<source_error> (resolve_source (store, source))
      != source_error::unavailable)
    return 4;
  if (!statement (
           observer,
           "SELECT 1 FROM versions v JOIN version_tags t ON t.version=v.id"
           " JOIN version_labels l ON l.version=v.id JOIN version_metadata m "
           "ON m.version=v.id"
           " WHERE v.id=? AND rating=4 AND tag=1 AND label=3 AND key='title' "
           "AND value='mist'",
           b.value)
           .step ())
    return 5;
  if (!remove_version (store, events, b) || remove_version (store, events, b)
      || find_version (observer, b) || !find_version (observer, c)
      || changes.size () != 4 || changes.back () != std::vector{ b })
    return 6;
  if (!_rejected ([&] { duplicate_version (store, events, b); })
      || changes.size () != 4)
    return 7;

  const auto d = import_source (store, events, occupied);
  const auto other = find_version (observer, d)->source;
  if (relink_source (store, events, source, original, occupied))
    return 8;
  std::ofstream (occupied) << "camera";
  if (relink_source (store, events, source, original, occupied)
      || changes.size () != 5)
    return 9;
  if (std::get<source_error> (resolve_source (store, other))
      != source_error::changed)
    return 10;

  std::ofstream (original) << "unrelated";
  if (!_rejected ([&] { import_source (store, events, original); })
      || statement (observer, "SELECT 1 FROM sources WHERE id=?",
                    pinned_source::read (original)->id ().bytes)
             .step ()
      || changes.size () != 5)
    return 11;
  if (std::get<source_error> (resolve_source (store, source))
      != source_error::changed)
    return 12;
  {
    catalog_write tx (store);
    statement (tx,
               "INSERT INTO file_intents(source,kind,old_path,new_path) "
               "VALUES(?,'move',?,?)",
               source.bytes, original.native (), moved.native ())
        .run ();
    tx.commit ();
  }
  if (relink_source (store, events, source, original, moved)
      || !_rejected ([&] { import_source (store, events, moved); })
      || changes.size () != 5)
    return 18;
  {
    catalog_write tx (store);
    statement (tx, "DELETE FROM file_intents").run ();
    tx.commit ();
  }
  if (!relink_source (store, events, source, original, moved)
      || changes.back () != std::vector{ a, c } || changes.size () != 6)
    return 13;
  if (std::get<resolved_source> (resolve_source (observer, source))
              .source.id ()
          != source
      || pinned_source::read (original)->id () == source)
    return 14;

  fs::copy_file (moved, cache);
  {
    catalog_write tx (store);
    statement (tx, "INSERT INTO locations(path,source,offline) VALUES(?,?,1)",
               cache.native (), source.bytes)
        .run ();
    tx.commit ();
  }
  if (std::get<resolved_source> (resolve_source (store, source)).offline)
    return 15;
  std::ofstream (moved) << "replaced";
  if (!std::get<resolved_source> (resolve_source (store, source)).offline)
    return 16;
  {
    catalog_write tx (store);
    statement (tx, "DELETE FROM locations WHERE path=?", moved.native ())
        .run ();
    tx.commit ();
  }
  fs::copy_file (cache, moved, fs::copy_options::overwrite_existing);
  if (!relink_source (store, events, source, {}, moved)
      || std::get<resolved_source> (resolve_source (store, source)).offline)
    return 19;
  if (!remove_version (store, events, c) || !remove_version (store, events, a)
      || !fs::exists (cache) || !fs::exists (moved))
    return 17;
  const auto fresh = import_source (store, events, moved);
  if (fresh == a || fresh == b || fresh == c
      || find_version (store, fresh)->head)
    return 20;
  if (!_rejected ([&] { import_source (store, events, paths.output); }))
    return 21;
}
