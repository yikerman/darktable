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
  browse_session browse;
  browse.refresh (store, { .hide_rejected = true });
  if (browse.anchor () || browse.step (1)
      || !browse.freeze ().versions.empty ())
    return 1;
  const auto a = add ("a"), b = add ("b"), c = add ("c"), d = add ("d"),
             e = add ("e");
  browse.refresh (store);
  const auto initial = browse.page (0, 10);
  if (initial.rows.size () != 5 || initial.rows.front ().id != a
      || initial.rows.back ().id != e || !browse.page (5, 1).rows.empty ()
      || browse.page (4, SIZE_MAX).rows.size () != 1)
    return 2;

  // row recycling does not require a collection refresh
  auto bound = initial.cell (0);
  auto accepts = [&] (browse_cell reply)
    { return bound == reply && browse.current (reply); };
  if (!accepts (initial.cell (0)))
    return 21;
  bound = initial.cell (1);
  if (accepts (initial.cell (0)) || !accepts (initial.cell (1)))
    return 22;

  if (!browse.select (initial.cell (3))
      || !browse.select (initial.cell (1), selection_mode::toggle)
      || browse.anchor () != b || !browse.hover (initial.cell (3)))
    return 3;
  const auto queued = browse.freeze ();
  if (queued.versions != std::vector{ b, d }
      || queued.generation != initial.generation)
    return 4;
  if (!browse.hover (initial.cell (4))
      || browse.freeze ().versions != std::vector{ e })
    return 5;

  // two rows before the successor disappear. repeated refresh must not skip c.
  change_facts (store, events, std::array{ a, b }, { .rejected = true });
  browse.refresh (store);
  if (accepts (initial.cell (1)))
    return 23;
  if (browse.anchor () != c || browse.position (c) != 0
      || browse.selection () != std::set{ d }
      || browse.freeze ().versions != std::vector{ d })
    return 6;
  const auto recycled = browse.page (0, 1).cell (0);
  browse.refresh (store);
  if (browse.anchor () != c || browse.current (recycled)
      || browse.hover (initial.cell (2)) || browse.select (initial.cell (0))
      || browse.focus (initial.cell (3)))
    return 7;
  if (!browse.step (1) || browse.anchor () != d || !browse.step (-1)
      || browse.step (-1) || browse.anchor () != c || initial.rows[1].rejected)
    return 8;

  auto page = browse.page (0, browse.size ());
  if (!browse.select (page.cell (0))
      || !browse.select (page.cell (2), selection_mode::extend)
      || browse.freeze ().versions != std::vector{ c, d, e })
    return 9;
  if (!browse.select (page.cell (1), selection_mode::extend)
      || browse.freeze ().versions != std::vector{ c, d })
    return 10;
  // a delayed command still applies to the old ordered selection, including a
  // hidden reject
  change_facts (store, events, queued.versions,
                { .rating = 4,
                  .labels = { { 2, true } },
                  .tags = { { "night", true } } });
  if (read_facts (store, b).rating != 4 || read_facts (store, d).rating != 4
      || read_facts (store, c).rating != 0)
    return 11;
  browse.refresh (
      store,
      { .minimum_rating = 4, .tag = "night", .label = 2, .descending = true });
  page = browse.page (0, browse.size ());
  if (page.rows.size () != 2 || page.cell (0).id != d || page.cell (1).id != b
      || !page.rows[1].rejected)
    return 12;
  browse.refresh (store, { .sort = browse_sort::rating, .descending = true });
  const auto rated = browse.page (0, 5);
  if (rated.rows.size () != 5 || rated.cell (0).id != d
      || rated.cell (1).id != e || rated.cell (2).id != c
      || rated.cell (3).id != b || rated.cell (4).id != a
      || browse.anchor () != d)
    return 13;
  browse.clear_selection ();
  if (!browse.focus (browse.page (4, 1).cell (0)) || browse.anchor () != a)
    return 14;
  remove_version (store, events, a);
  browse.refresh (store);
  if (browse.anchor () != b)
    return 15;

  const auto duplicate = duplicate_version (store, events, d);
  const auto hidden = duplicate_version (store, events, d);
  change_facts (store, events, std::array{ hidden }, { .rejected = true });
  browse.refresh (store, { .hide_rejected = true, .group_sources = true });
  page = browse.page (0, browse.size ());
  if (page.rows.size () != 3 || page.rows[1].id != d
      || page.rows[1].group_size != 2 || browse.position (duplicate)
      || !browse.select (page.cell (1)))
    return 16;
  const auto group = browse.freeze ();
  if (group.versions != std::vector{ d, duplicate }
      || browse.freeze (false).versions != std::vector{ d })
    return 17;
  if (!browse.expand (page.cell (1), true) || browse.current (page.cell (1))
      || browse.size () != 4 || browse.freeze ().versions != std::vector{ d })
    return 18;
  const auto last = browse.page (3, 2).cell (0);
  if (last.id != duplicate || !browse.focus (last)
      || !browse.expand (last, false) || browse.anchor () != d
      || browse.position (duplicate) || browse.hover (last))
    return 19;
  browse.refresh (store, { .tag = "no match" });
  if (browse.size () || browse.anchor () || !browse.selection ().empty ()
      || !browse.freeze ().versions.empty ()
      || group.versions != std::vector{ d, duplicate })
    return 20;
  browse.refresh (store, { .minimum_rating = 4 });
  if (browse.anchor () != b || browse.freeze ().versions != std::vector{ b })
    return 24;
}
