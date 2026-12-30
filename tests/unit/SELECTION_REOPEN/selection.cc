/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/browse.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/UPGRADE/stored.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;
using cases::check;
using catalog_detail::saved_selection;

namespace
{
browse_session
_reopen (catalog_store &store, const browse_query &filter = {})
{
  browse_session b;
  b.refresh (store, filter);
  saved_selection (store).restore (b);
  return b;
}

bool
_fails (auto run)
{
  try
    {
      run ();
    }
  catch (const std::runtime_error &)
    {
      return true;
    }
  return false;
}
}

int
main ()
{
  cases::profile paths;
  const auto legacy = paths.home / "legacy.db";
  cases::restore_dump (legacy, "catalog-5.sql");
  {
    catalog_store old (legacy);
    const auto browse = _reopen (old);
    check (browse.size () == 1 && browse.selection ().empty ());
    const auto version = browse.page (0, 1).cell (0).id;
    const auto before = cases::library_state (old);
    saved_selection (old).save ({ version });
    check (_reopen (old).selection () == std::set{ version });
    check (cases::library_state (old) == before);
  }

  catalog_store store (paths.database);
  edit_events events;
  const auto add = [&] (const char *name)
    {
      std::ofstream (paths.output / name) << name;
      return import_source (store, events, paths.output / name);
    };
  const auto a = add ("a"), b = add ("b"), c = add ("c"), d = add ("d");
  const auto copy = duplicate_version (store, events, b);
  const auto snapshot = saved_selection (store);
  check (_reopen (store).selection ().empty ());
  snapshot.save ({ b, d });
  auto descending = _reopen (store, { .descending = true });
  check (descending.anchor () == d
         && descending.selection () == std::set{ b, d });
  check (descending.freeze ().versions == std::vector{ d, b });
  check (descending.select ({ descending.generation (), a },
                            selection_mode::extend));
  check (descending.selection () == std::set{ a, b });

  // an older window cannot replace a later accepted selection
  snapshot.save ({ b, d });
  check (_fails ([&] { snapshot.save ({ c }); }));
  check (_reopen (store).selection () == std::set{ b, d });
  {
    catalog_write held (store);
    saved_selection (store).save ({ b, d });
  }

  change_facts (store, events, std::array{ b }, { .rejected = true });
  check (_reopen (store, { .hide_rejected = true }).selection ()
         == std::set{ d });
  auto editing = _reopen (store);
  const browse_query hidden{ .hide_rejected = true };
  editing.accept (hidden, collect (store, hidden, {}), {},
                  browse_mode::editing);
  check (editing.edit_target () == b && editing.filename (b) == "b");
  editing.leave_editor ();
  check (editing.filename (b).empty ());
  check (remove_version (store, events, d));
  check (_reopen (store).selection () == std::set{ b });
  saved_selection (store).save ({ copy });
  check (_reopen (store).selection () == std::set{ copy });
  check (_reopen (store, { .group_sources = true }).selection ().empty ());
  saved_selection (store).save ({ b });
  const auto grouped = _reopen (store, { .group_sources = true });
  check (grouped.selection () == std::set{ b }
         && grouped.freeze (false).versions == std::vector{ b }
         && grouped.freeze ().versions == std::vector{ b, copy });

  for (const auto text :
       { "1 x", "1 2", "1 1 ", "0 ", "-2 ", "2 9223372036854775808 " })
    {
      save_setting (store, "browse", "selection", text);
      browse_session browse;
      browse.refresh (store);
      check (
          cases::rejected ([&] { saved_selection (store).restore (browse); }));
      check (browse.selection ().empty ());
    }

  saved_selection (store).save ({});
  const auto prior = saved_selection (store);
  const auto next = paths.home / "other.db";
  {
    catalog_store other (next);
    check (import_source (other, events, paths.output / "c") == a);
    check (import_source (other, events, paths.output / "a") == b);
  }
  std::filesystem::rename (paths.database, paths.home / "first.db");
  std::filesystem::rename (next, paths.database);
  check (_fails ([&] { prior.save ({ b }); }));
  auto replaced = catalog_store::existing (paths.database);
  check (_reopen (replaced).selection ().empty ());
}
