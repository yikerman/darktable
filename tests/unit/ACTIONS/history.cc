/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/photo_groups.h"
#include "session/catalog_history.hpp"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error (std::to_string (at.line ()));
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  catalog_history history (store, events);
  const auto path = paths.home / "picture";
  std::ofstream (path) << "camera bytes";
  const auto a = import_source (store, events, path);
  const auto b = duplicate_version (store, events, a);
  auto facts = [&] { return read_facts (store, a); };
  auto mark = [&] (facts_patch patch)
    { history.record (change_facts (store, events, std::array{ a }, patch)); };
  mark ({ .rating = 4 });
  mark ({ .rejected = true });
  mark ({ .rating = 2, .rejected = false });
  _check (history.undo () && facts ().rating == 4 && facts ().rejected);
  _check (history.undo () && facts ().rating == 4 && !facts ().rejected);
  mark ({ .rating = 4 });
  _check (history.can_redo () && history.redo () && facts ().rejected);
  history.record (ungroup_versions (store, events, std::array{ b }));
  _check (!history.can_redo () && read_place (store, b)->leader == b);
  auto region = geo::save_region (
      store, events,
      { "town", geo::shape::rectangle, { { 1, 2 }, { 3, 4 } } });
  history.record (geo::region_change{ region.id, {}, region.value });
  _check (history.undo () && geo::regions (store).empty ());
  _check (history.undo () && read_place (store, b)->leader == a);
  _check (history.redo () && history.redo ()
          && geo::regions (store).front ().id == region.id);
  geo::delete_region (store, events, region);
  history.record (geo::region_change{ region.id, region.value, {} });
  _check (history.undo ()
          && geo::regions (store).front ().value == region.value);
  _check (history.redo () && geo::regions (store).empty ());
  history.record (remove_versions (store, events, std::array{ a, b }));
  _check (!find_version (store, a) && !find_version (store, b));
  _check (history.undo () && find_version (store, a)
          && find_version (store, b));
  mark ({ .rating = 3 });
  auto other = catalog_store::existing (paths.database);
  change_facts (other, events, std::array{ a }, { .rating = 1 });
  _check (!history.undo () && facts ().rating == 1 && !history.can_redo ());
  change_facts (other, events, std::array{ a }, { .rating = 3 });
  _check (history.undo () && facts ().rating == 4);
}
