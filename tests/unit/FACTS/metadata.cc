/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "tests/unit/support/profile.h"
#include <fstream>

using namespace dt;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database), reader (paths.database);
  edit_events events;
  const auto path = paths.output / "source";
  std::ofstream (path) << "camera";
  const auto a = import_source (store, events, path);
  const auto b = duplicate_version (store, events, a);
  std::vector<catalog_change> changes;
  auto observer = events.subscribe (
      [&] (const edit_event &e)
        { changes.push_back (std::get<catalog_change> (e)); });
  const auto empty = read_facts (store, a);
  facts_patch patch{ .rating = 4,
                     .labels = { { 3, true } },
                     .tags = { { "family", true } },
                     .metadata = { { "title", "home" } } };
  try
    {
      change_facts (store, events, std::array{ a, version_id{ 999 } }, patch);
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }
  if (!changes.empty () || read_facts (reader, a) != empty)
    return 2;
  const auto batch = change_facts (store, events, std::array{ a, a }, patch);
  if (changes.size () != 1 || changes[0].versions != std::vector{ a }
      || read_facts (reader, b) != empty)
    return 3;
  const auto facts = read_facts (reader, a);
  if (facts.rating != 4 || !facts.tags.contains ("family")
      || !facts.labels.contains (3) || facts.metadata.at ("title") != "home")
    return 4;
  change_facts (store, events, std::array{ a }, patch);
  if (changes.size () != 1)
    return 5;

  const auto reject
      = change_facts (store, events, std::array{ a }, { .rejected = true });
  const auto copy = duplicate_version (store, events, a);
  if (!read_facts (reader, copy).rejected
      || read_facts (reader, copy).rating != 4)
    return 6;
  if (undo_facts (store, events, batch) || !undo_facts (store, events, reject)
      || read_facts (reader, a) != facts)
    return 7;
  if (!undo_facts (store, events, batch) || read_facts (reader, a) != empty
      || suggest_tags (reader, "family").size () != 1)
    return 8;
  const auto typo = attach_tag (store, events, std::array{ a }, "famly");
  if (!undo_facts (store, events, typo)
      || !suggest_tags (reader, "famly").empty ())
    return 10;

  const auto all
      = change_facts (store, events, std::array{ a, b }, { .rating = 3 });
  change_facts (store, events, std::array{ b }, { .rating = 2 });
  const auto count = changes.size ();
  if (undo_facts (store, events, all) || changes.size () != count
      || read_facts (reader, a).rating != 3
      || read_facts (reader, b).rating != 2)
    return 9;
}
