/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/browse.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto add = [&] (const char *name)
    {
      std::ofstream (paths.output / name) << name;
      return import_source (store, events, paths.output / name);
    };
  const auto a = add ("a"), gap = add ("gap"), b = add ("b"), c = add ("c"),
             d = add ("d");
  remove_version (store, events, gap);

  using enum selection_mode;
  browse_session browse;
  browse.refresh (store);
  const auto cell = [&] (version_id id)
    { return browse_cell{ browse.generation (), id }; };
  const auto strip = [&] (version_id id, selection_mode mode)
    { return browse.select (cell (id), mode, browse_mode::editing); };
  if (!browse.select (cell (b)) || !strip (c, toggle) || !strip (c, toggle)
      || browse.selection () != std::set{ b } || !strip (a, extend)
      || browse.selection () != std::set{ a, b } || browse.anchor () != b)
    return 1;
  const auto batch = browse.freeze ();
  if (batch.versions != std::vector{ a, b })
    return 2;

  // without an explicit pivot each Shift starts at the last selected row
  if (!strip (b, extend) || browse.selection () != std::set{ b }
      || !strip (c, toggle) || !strip (c, toggle) || !strip (d, extend)
      || browse.selection () != std::set{ b, c, d } || !strip (a, extend)
      || browse.selection () != std::set{ a, b, c, d }
      || browse.anchor () != b)
    return 3;

  for (auto mode : { browse_mode::editing, browse_mode::collection })
    {
      if (!browse.select (cell (b)) || !browse.select (cell (b), toggle, mode)
          || !browse.selection ().empty ()
          || !browse.select (cell (c), extend, mode)
          || browse.selection () != std::set{ c }
          || !browse.select (cell (d), extend, mode)
          || browse.selection () != std::set{ c, d }
          || !browse.select (cell (a), extend, mode)
          || browse.selection () != std::set{ a, b, c })
        return 4;
    }

  if (!browse.select (cell (d)) || !browse.select (cell (b), toggle)
      || !browse.select (cell (c), toggle)
      || !browse.select (cell (c), toggle))
    return 5;
  const auto old = cell (a);
  browse.refresh (store, { .descending = true });
  if (browse.select (old, extend) || browse.selection () != std::set{ b, d }
      || !browse.select (cell (a), extend)
      || browse.freeze ().versions != std::vector{ b, a }
      || !browse.select (cell (c)) || batch.versions != std::vector{ a, b })
    return 6;

  change_facts (store, events, batch.versions, { .rating = 4 });
  if (read_facts (store, a).rating != 4 || read_facts (store, b).rating != 4
      || read_facts (store, c).rating != 0
      || read_facts (store, d).rating != 0)
    return 7;

  const auto copy = duplicate_version (store, events, b);
  browse.refresh (store, { .group_sources = true });
  if (!browse.expand (cell (b), true) || !browse.select (cell (b))
      || !browse.select (cell (copy), toggle))
    return 8;
  const auto hidden = cell (copy);
  if (!browse.expand (hidden, false) || browse.select (hidden, extend)
      || browse.select (cell (copy), extend)
      || !browse.select (cell (a), extend)
      || browse.freeze (false).versions != std::vector{ a, b }
      || browse.freeze ().versions != std::vector{ a, b, copy })
    return 9;

  if (!browse.select (cell (d), toggle) || !remove_version (store, events, d))
    return 10;
  browse.refresh (store);
  if (!browse.select (cell (c), extend)
      || browse.freeze (false).versions != std::vector{ b, c }
      || browse.freeze ().versions != std::vector{ b, c, copy })
    return 11;
}
