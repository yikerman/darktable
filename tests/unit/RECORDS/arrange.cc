/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/photo_groups.h"
#include "tests/unit/RECORDS/state.h"

#include <algorithm>
#include <fstream>
#include <random>

using namespace dt;
using cases::check;

static std::vector<version_id>
_order (catalog_store &store)
{
  std::vector<version_id> ids;
  statement rows (store,
                  "SELECT id FROM versions WHERE removed=0 ORDER BY sequence");
  while (rows.step ())
    ids.push_back ({ rows.integer (0) });
  return ids;
}

static void
_keys ()
{
  using catalog_detail::order_key;
  std::mt19937 random (7);
  // keys of imported photographs, two of which start with each other's digits
  std::vector<std::string> keys{ "",
                                 "0000000000000001g",
                                 "0000000000000002g",
                                 "000000000000000fg",
                                 "0000000000000010g",
                                 "ffffffffffffffffg" };
  for (int i = 0; i < 4000; ++i)
    {
      const auto at
          = i < 2000 ? 1 + i % 3 : 1 + random () % (keys.size () - 1);
      const auto key = order_key (keys[at - 1], keys[at]);
      check (keys[at - 1] < key && key < keys[at] && key.back () != '0'
             && key.back () != 'g');
      keys.insert (keys.begin () + at, key);
    }
  std::string last = "0000000000000009g";
  for (int i = 0; i < 100; ++i)
    {
      const auto key = order_key (last, last + "g");
      check (key > last && key < "000000000000000ag");
      last = key;
    }
}

int
main ()
{
  const cases::profile paths;
  catalog_store store (paths.database), reader (paths.database);
  edit_events events;
  int notices = 0;
  auto listener = events.subscribe ([&] (const edit_event &) { ++notices; });
  std::vector<version_id> v;
  for (char name = 'a'; name < 'g'; ++name)
    {
      const auto path = paths.output / std::string (1, name);
      std::ofstream (path) << name;
      v.push_back (import_source (store, events, path));
    }
  const auto place
      = [&] (version_id id) { return read_place (reader, id).value (); };
  using ids = std::vector<version_id>;
  _keys ();

  // a group survives its leader
  check (place (v[0]).group != place (v[1]).group
         && place (v[1]).leader == v[1]);
  const auto alone = cases::library_state (reader);
  notices = 0;
  const auto grouped
      = group_versions (store, events, std::array{ v[0], v[1], v[2] });
  check (notices == 1 && grouped.places.size () == 2);
  const auto group = place (v[0]).group;
  for (int i : { 0, 1, 2 })
    check (place (v[i]).group == group && place (v[i]).leader == v[0]);
  const auto together = cases::library_state (reader);
  const auto removed = remove_versions (store, events, std::array{ v[0] });
  check (!read_place (reader, v[0]) && place (v[1]).group == group
         && place (v[1]).leader == v[1] && place (v[2]).leader == v[1]);
  check (!find_version (reader, v[0])
         && cases::rejected ([&] { lead_group (store, events, v[0]); }));
  cases::check_groups (reader);
  check (undo_facts (store, events, removed)
         && cases::library_state (reader) == together);
  const auto led = lead_group (store, events, v[2]);
  check (place (v[0]).leader == v[2] && place (v[0]).group == group);
  // the leader was appointed later than the grouping
  check (!undo_facts (store, events, grouped) && place (v[0]).leader == v[2]);
  check (undo_facts (store, events, led)
         && undo_facts (store, events, grouped));
  check (cases::library_state (reader) == alone);
  check (undo_facts (store, events, inverse (grouped))
         && cases::library_state (reader) == together);
  const auto parted
      = ungroup_versions (store, events, std::array{ v[0], v[1], v[2] });
  check (place (v[0]).group != place (v[1]).group
         && place (v[2]).group == group && place (v[2]).leader == v[2]);
  check (undo_facts (store, events, parted)
         && cases::library_state (reader) == together);
  const auto unchanged = notices;
  check (lead_group (store, events, v[0]).empty () && notices == unchanged);
  check (cases::rejected (
      [&]
        {
          group_versions (store, events, std::array{ v[0], version_id{ 99 } });
        }));
  check (cases::library_state (reader) == together);

  // a copy keeps the group, the place beside the original and the import time
  const auto copied = duplicate_versions (store, events, std::array{ v[1] });
  const auto copy = copied.places.begin ()->first;
  check (copied.places.size () == 1 && place (copy).group == group
         && !copied.places.at (copy).before);
  check (_order (reader) == ids{ v[0], v[1], copy, v[2], v[3], v[4], v[5] });
  check (read_activity (reader, copy).imported
         == read_activity (reader, v[1]).imported);
  check (undo_facts (store, events, copied)
         && cases::library_state (reader) == together);
  check (undo_facts (store, events, inverse (copied))
         && find_version (reader, copy));
  check (undo_facts (store, events, copied));

  // moved photographs take the given order, all others keep theirs
  const auto moved
      = move_versions (store, events, std::array{ v[5], v[0], v[3] }, v[2]);
  check (moved.places.size () == 3
         && _order (reader) == ids{ v[1], v[5], v[0], v[3], v[2], v[4] });
  move_versions (store, events, std::array{ v[1] }, std::nullopt);
  move_versions (store, events, std::array{ v[4] }, v[5]);
  check (_order (reader) == ids{ v[4], v[5], v[0], v[3], v[2], v[1] });
  const auto late = paths.output / "late";
  std::ofstream (late) << "late";
  v.push_back (import_source (store, events, late));
  check (_order (reader).back () == v.back ());
  check (cases::rejected (
      [&] { move_versions (store, events, std::array{ v[1] }, v[1]); }));
  check (cases::rejected (
      [&] { move_versions (store, events, std::array{ v[1] }, copy); }));

  // definitions and names of tags
  const std::array words{
    tag_definition{ "place", true },
    tag_definition{ "place|sea", false, false, { "ocean", "mer" } },
    tag_definition{ "place|sea|bay" }, tag_definition{ "water", false, true }
  };
  const auto undefined = cases::library_state (reader);
  const auto defined = define_tags (store, events, words);
  check (defined.tags.size () == 4
         && define_tags (store, events, words).empty ());
  check (undo_facts (store, events, defined)
         && cases::library_state (reader) == undefined);
  check (undo_facts (store, events, inverse (defined)));
  change_facts (store, events, std::array{ v[0], v[1] },
                { .tags = { { "place|sea", true } } });
  change_facts (store, events, std::array{ v[1], v[2] },
                { .tags = { { "water", true }, { "place|sea|bay", true } } });
  auto dictionary = list_tags (reader);
  check (dictionary.size () == 4 && dictionary[1].tag == words[1]
         && dictionary[1].photographs == 2);
  const auto named = cases::library_state (reader);
  const auto renamed = move_tag (store, events, "place|sea", "coast");
  check (renamed && renamed->versions.empty () && renamed->tags.size () == 2);
  check (read_facts (reader, v[1]).tags
         == std::set<std::string>{ "coast", "coast|bay", "water" });
  check (undo_facts (store, events, *renamed)
         && cases::library_state (reader) == named);
  check (!move_tag (store, events, "place|sea", "water")
         && cases::library_state (reader) == named);
  const auto merged = move_tag (store, events, "place|sea", "water", true);
  check (merged
         && read_facts (reader, v[0]).tags
                == std::set<std::string>{ "water" });
  check (read_facts (reader, v[1]).tags
             == std::set<std::string>{ "water", "water|bay" }
         && list_tags (reader).size () == 3);
  check (undo_facts (store, events, *merged)
         && cases::library_state (reader) == named);
  // a tag can move below itself, and a similar name is not below it
  define_tags (store, events, std::array{ tag_definition{ "place|seaside" } });
  check (move_tag (store, events, "place|sea", "place|sea|bay").has_value ());
  check (read_facts (reader, v[1]).tags
         == std::set<std::string>{ "place|sea|bay", "place|sea|bay|bay",
                                   "water" });
  dictionary = list_tags (reader);
  check (std::ranges::any_of (dictionary, [] (const auto &t)
                                { return t.tag.name == "place|seaside"; }));
  for (const char *bad : { "", "|a", "a|", "a||b" })
    check (cases::rejected ([&] { move_tag (store, events, "water", bad); })
           && cases::rejected (
               [&] { attach_tag (store, events, std::array{ v[0] }, bad); }));

  // deleting reaches removed photographs, which can still come back
  const auto before = cases::library_state (reader);
  const auto gone = remove_versions (store, events, std::array{ v[1] });
  const auto deleted
      = delete_tags (store, events, std::array{ std::string ("water") });
  const auto again = change_facts (store, events, std::array{ v[2] },
                                   { .tags = { { "water", true } } });
  check (undo_facts (store, events, again)
         && undo_facts (store, events, deleted)
         && undo_facts (store, events, gone));
  check (cases::library_state (reader) == before);

  // a camera fact with a unit is a typing error
  check (cases::rejected (
      [&]
        {
          change_facts (store, events, std::array{ v[0] },
                        { .metadata = { { "iso", "100 ISO" } } });
        }));

  // numbers sort and compare as numbers, by the same conversion in SQL and in
  // C++
  change_facts (store, events, std::array{ v[0] },
                { .metadata = { { "iso", "1e2" }, { "title", "10 b" } } });
  check (read_facts (reader, v[0]).metadata.at ("iso") == "100");
  change_facts (store, events, std::array{ v[1] },
                { .metadata = { { "iso", "9" }, { "exposure", ".008" } } });
  change_facts (store, events, std::array{ v[2] },
                { .metadata = { { "iso", "10" }, { "exposure", "0.0125" } } });
  {
    ids by_iso;
    statement rows (reader, "SELECT version,key,value,number FROM "
                            "photo_metadata ORDER BY key<>'iso',number");
    while (rows.step ())
      {
        const auto value = fact_number (rows.text (2));
        check (rows.is_null (3) ? !value : value == rows.real (3));
        if (rows.text (1) == "iso")
          by_iso.push_back ({ rows.integer (0) });
      }
    check (by_iso == ids{ v[1], v[2], v[0] });
    const std::array range{ fact_condition{ "iso", {}, 9.5, 100 } };
    statement within (
        reader,
        "SELECT group_concat(version) FROM photo_metadata WHERE key='iso'"
        " AND number BETWEEN 9.5 AND 100");
    check (within.step ());
    std::string matching;
    for (auto id : ids{ v[0], v[1], v[2] })
      if (matches (range, effective_metadata (reader, id)))
        matching += (matching.empty () ? "" : ",") + std::to_string (id.value);
    check (within.text (0) == matching
           && matching
                  == std::to_string (v[0].value) + ","
                         + std::to_string (v[2].value));
    check (statement (reader, "SELECT 1 FROM photo_metadata WHERE "
                              "key='exposure' AND number=0.008")
               .step ());
  }

  // a row that names only the oldest columns gets its group, place and time
  {
    catalog_write tx (store);
    statement (tx,
               "INSERT INTO versions(source,head,rating,rejected) SELECT "
               "source,head,3,1 FROM versions WHERE id=?",
               v[3].value)
        .run ();
    tx.commit ();
    cases::check_groups (reader);
    const auto plain = _order (reader).back ();
    check (place (plain).leader == plain
           && read_activity (reader, plain).imported
           && read_facts (reader, plain).rating == 3);
    remove_versions (store, events, std::array{ plain });
  }

  save_setting (store, "export", "web", "small");
  save_setting (store, "export", "web", "large");
  save_setting (store, "layout", "web", "other");
  check (saved_settings (reader, "export")
         == std::map<std::string, std::string>{ { "web", "large" } });
  save_setting (store, "export", "web", {});
  check (saved_settings (reader, "export").empty ()
         && saved_settings (reader, "layout").size () == 1);

  // any sequence of actions can be taken back and repeated step by step
  std::mt19937 random (11);
  const auto pick = [&] (int n) { return int (random () % n); };
  std::vector<facts_change> history;
  std::vector<std::string> states{ cases::library_state (reader) };
  while (history.size () < 400)
    {
      auto present = _order (reader);
      std::ranges::shuffle (present, random);
      const ids some (present.begin (),
                      present.begin ()
                          + std::min<int> (1 + pick (3), present.size ()));
      const auto name
          = std::string{ "xyz"[pick (3)] } + (pick (2) ? "|w" : "");
      std::optional<facts_change> change;
      switch (pick (10))
        {
        case 0:
          change = group_versions (store, events, some);
          break;
        case 1:
          change = ungroup_versions (store, events, some);
          break;
        case 2:
          change = lead_group (store, events, some.front ());
          break;
        case 3:
          if (present.size () > 4)
            change = remove_versions (store, events, some);
          break;
        case 4:
          if (present.size () < 12)
            change = duplicate_versions (store, events, some, pick (2));
          break;
        case 5:
          change = move_versions (store, events, some,
                                  some.size () < present.size () && pick (4)
                                      ? std::optional (present.back ())
                                      : std::nullopt);
          break;
        case 6:
          change = define_tags (
              store, events,
              std::array{ tag_definition{ name,
                                          bool (pick (2)),
                                          bool (pick (2)),
                                          { std::to_string (pick (3)) } } });
          break;
        case 7:
          try
            {
              change = move_tag (store, events, name,
                                 std::string{ "xyz"[pick (3)] }, pick (2));
            }
          catch (const std::invalid_argument &)
            {
            }
          break;
        case 8:
          try
            {
              change = delete_tags (store, events, std::array{ name });
            }
          catch (const std::invalid_argument &)
            {
            }
          break;
        default:
          change = change_facts (
              store, events, some,
              { .rating = pick (6),
                .rejected = pick (2) == 1,
                .labels = { { pick (5), pick (2) } },
                .tags = { { name, pick (4) != 0 } },
                .metadata = { { "title", std::to_string (pick (9)) } } });
        }
      if (!change || change->empty ())
        continue;
      cases::check_groups (reader);
      history.push_back (std::move (*change));
      states.push_back (cases::library_state (reader));
    }
  for (auto i = history.size (); i-- > 0;)
    {
      check (undo_facts (store, events, history[i]));
      check (cases::library_state (reader) == states[i]);
    }
  for (std::size_t i = 0; i < history.size (); ++i)
    {
      check (undo_facts (store, events, inverse (history[i])));
      check (cases::library_state (reader) == states[i + 1]);
    }
  cases::check_groups (reader);
}
