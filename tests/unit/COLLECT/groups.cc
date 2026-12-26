/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/browse.h"
#include "catalog/photo_groups.h"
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
  const auto a = add ("a"), b = add ("b"), c = add ("c"), d = add ("d");
  group_versions (store, events, std::array{ b, c, a });
  change_facts (store, events, std::array{ b }, { .rejected = true });
  change_facts (store, events, std::array{ a },
                { .labels = { { 0, true }, { 4, true } } });
  move_versions (store, events, std::array{ d }, b);

  browse_session browse;
  browse.refresh (store, { .group_sources = true });
  const auto page = browse.page (0, 4);
  if (page.rows.size () != 2 || page.cell (0).id != b || page.cell (1).id != d
      || page.rows[0].group_size != 3 || browse.filename (a) != "a")
    return 1;
  if (!browse.expand (page.cell (0), true) || browse.size () != 4
      || !browse.expand (browse.page (2, 1).cell (0), false))
    return 2;
  browse.refresh (store, { .hide_rejected = true, .group_sources = true });
  if (browse.position (c) != 0 || browse.position (a)
      || !browse.select (browse.page (0, 1).cell (0))
      || browse.freeze ().versions != std::vector{ a, c })
    return 3;

  browse.refresh (store, { .sort = browse_sort::custom });
  const auto custom = browse.page (0, 4);
  const auto &first = custom.rows.at (0);
  if (first.id != a || first.path != paths.output / "a"
      || first.labels != std::set{ 0, 4 } || first.group_size != 3
      || custom.cell (1).id != d || custom.cell (2).id != b
      || custom.cell (3).id != c)
    return 4;
  if (!browse.select (custom.cell (0)) || !browse.hover (custom.cell (1))
      || browse.freeze ().versions != std::vector{ d }
      || browse.freeze (true, false).versions != std::vector{ a })
    return 5;
  browse.clear_selection ();
  if (browse.freeze (true, false).versions != std::vector{ a })
    return 6;

  const auto filter = [&] (const browse_query &q)
    { browse.accept (q, collect (store, q, {}), {}, browse_mode::editing); };
  for (int direction : { -1, 1 })
    {
      filter ({});
      if (!browse.focus ({ browse.generation (), b }))
        return 7;
      filter ({ .hide_rejected = true });
      if (browse.edit_target () != b || browse.position (b)
          || browse.anchor () != c)
        return 8;
      if (!browse.step (direction, browse_mode::editing)
          || browse.edit_target () != (direction > 0 ? c : a))
        return 9;
    }
  filter ({});
  browse.focus ({ browse.generation (), b });
  filter ({ .minimum_rating = 5 });
  if (browse.anchor () || browse.edit_target () != b
      || browse.step (1, browse_mode::editing))
    return 10;
  filter ({ .hide_rejected = true, .descending = true });
  if (!browse.step (1, browse_mode::editing) || browse.edit_target () != c)
    return 11;
  filter ({});
  browse.focus ({ browse.generation (), b });
  filter ({ .hide_rejected = true });
  filter ({});
  if (browse.edit_target () != b || browse.anchor () != b)
    return 12;
  filter ({ .hide_rejected = true });
  browse.leave_editor ();
  if (browse.edit_target () != c)
    return 13;
}
