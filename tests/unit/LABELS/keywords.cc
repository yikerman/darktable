/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "session/catalog_history.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  catalog_history history (store, events);
  auto file = paths.home / "keywords.txt";
  std::ofstream (file) << "[places]\r\n\t{where}\r\n\tsea\n\t\t{ocean}\n\t\t{"
                          "mer}\n\t\tbay\nplaces abroad\nwater\n";
  const std::vector<tag_definition> expected{
    { "places", true, false, { "where" } },
    { "places|sea", false, false, { "mer", "ocean" } },
    { "places|sea|bay" },
    { "places abroad" },
    { "water" }
  };
  const auto words = read_keywords (file);
  if (words != expected)
    return 1;
  history.record (define_tags (store, events, words));
  write_keywords (file, list_tags (store));
  if (read_keywords (file) != expected || !history.undo ()
      || !list_tags (store).empty () || !history.redo ())
    return 2;
  std::ofstream (file) << "{orphan}\n";
  try
    {
      read_keywords (file);
      return 3;
    }
  catch (const std::invalid_argument &)
    {
    }

  const auto a = paths.home / "a.tif", b = paths.home / "b.tif";
  cases::write_chart (a, 1);
  cases::write_chart (b, 2);
  const auto ids = import_photos (
      store, events, std::array{ prepare_import (a), prepare_import (b) });
  const auto first = std::array{ ids.front () },
             second = std::array{ ids.back () };
  history.record (attach_tag (store, events, ids, "places|sea"));
  history.record (attach_tag (store, events, first, "places|sea|bay"));
  history.record (attach_tag (store, events, second, "water"));
  const auto counts = selected_tags (store, ids);
  if (counts.at ("places|sea") != 2 || counts.at ("places|sea|bay") != 1)
    return 4;
  if (internal_tags (store, ids).at ("darktable|format|tif") != 2
      || suggested_tags (store, first, 50, {}, 0)
             != std::set<std::string>{ "water" }
      || !suggested_tags (store, first, 100, {}, 0).empty ()
      || !suggested_tags (store, ids, 0, {}, 0).empty ()
      || !suggested_tags (store, {}, 0, {}, 0).empty ())
    return 11;
  const std::vector<std::string> recent{ "missing", "places|sea", "water",
                                         "places|sea|bay" };
  if (suggested_tags (store, ids, 100, recent, 1)
          != std::set<std::string>{ "water" }
      || !suggested_tags (store, ids, 100, recent, -1).empty ())
    return 12;
  const auto before = list_tags (store);
  if (before[0].photographs || before[2].photographs != 2
      || before[2].tag.synonyms.size () != 2)
    return 5;
  const auto one = read_facts (store, ids.front ()),
             two = read_facts (store, ids.back ());
  history.record (
      move_tag (store, events, "places", "travel|places").value ());
  if (read_facts (store, ids.front ()).tags
          != std::set<std::string>{ "travel|places|sea",
                                    "travel|places|sea|bay" }
      || read_facts (store, ids.back ()).tags
             != std::set<std::string>{ "travel|places|sea", "water" }
      || !history.undo () || read_facts (store, ids.front ()) != one
      || read_facts (store, ids.back ()) != two)
    return 6;
  if (move_tag (store, events, "places|sea", "water")
      || read_facts (store, ids.front ()) != one)
    return 7;
  history.record (
      move_tag (store, events, "places|sea", "water", true).value ());
  if (read_facts (store, ids.front ()).tags
          != std::set<std::string>{ "water", "water|bay" }
      || read_facts (store, ids.back ()).tags
             != std::set<std::string>{ "water" }
      || !history.undo () || read_facts (store, ids.front ()) != one
      || read_facts (store, ids.back ()) != two || !history.redo ()
      || !history.undo ())
    return 8;
  history.record (
      delete_tags (store, events, std::array{ std::string ("places|sea") }));
  if (!history.undo () || read_facts (store, ids.front ()) != one
      || read_facts (store, ids.back ()) != two)
    return 9;
  if (!history.undo () || !history.undo () || !history.undo ()
      || !history.undo () || history.can_undo ()
      || !list_tags (store).empty ())
    return 10;

  const auto other = paths.home / "same.tif";
  std::filesystem::copy_file (a, other);
  const auto copy = import_source (store, events, other);
  const auto duplicate = duplicate_version (store, events, copy);
  auto version = [&] (version_id id)
    {
      return selected_information (store, std::array{ id })
          .library.at ("version");
    };
  if (version (ids.front ()) != "0" || version (copy) != "0"
      || version (duplicate) != "1")
    return 13;

  attach_tag (store, events, std::array{ ids.front (), copy, duplicate },
              "coast");
  attach_tag (store, events, std::array{ copy }, "harbor");
  if (suggested_tags (store, first, 50, {}, 0)
          != std::set<std::string>{ "harbor" }
      || !suggested_tags (store, first, 51, {}, 0).empty ())
    return 14;

  const std::array<listed_tag, 2> dictionary{
    listed_tag{ 1, { "darktable|format|tif" }, 2 },
    listed_tag{ 2, { "harbor" }, 1 }
  };
  write_keywords (file, dictionary);
  if (read_keywords (file) != std::vector<tag_definition>{ { "harbor" } })
    return 15;
}
