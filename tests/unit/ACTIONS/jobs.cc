/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/local_copy.h"
#include "catalog/photo_groups.h"
#include "ops/crop/settings.h"
#include "session/catalog_history.hpp"
#include "session/jobs/library_jobs.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"

using namespace dt;
using cases::check;
namespace fs = std::filesystem;
using enum ops::orientation;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  catalog_history history (store, events);
  auto first = paths.home / "a.tif", second = paths.home / "b.tif";
  cases::write_chart (first, 6);
  cases::write_chart (second, 1);
  const auto ids = import_photos (
      store, events,
      std::array{ prepare_import (first), prepare_import (second) });
  const auto a = ids.front (), b = ids.back ();
  const auto va = [&] { return find_version (store, a).value (); };
  const auto read
      = [&] { return load_owned_revision (store, *va ().head).root; };
  const auto initial = va ().head;
  const auto seed = load_owned_revision (store, *initial);
  auto root = *seed.root;
  const crop_settings crop{ .125f, .25f, .625f, .875f };
  root.stack
      = { { { 1 }, ops::flip_settings{ left }, false }, { { 2 }, crop } };
  auto revision = save_revision (
      store, events, va (), checked (validate_order (root)), seed.resources);
  check (revision.has_value ());
  const auto turn = [&] (ops::orientation step)
    {
      history.record (
          rotate_photos (store, events, std::array{ va () }, step));
    };
  turn (automatic);
  check (va ().head == revision && !history.can_undo ());
  turn (right);
  auto rotated = read ();
  check (rotated->stack[0].enabled
         && rotated->stack[0].params.as<ops::flip_settings> ().value == half);
  check (rotated->stack[1].params.as<crop_settings> ()
         == crop_settings{ .125f, .125f, .75f, .625f });
  const auto turned = va ().head;
  turn (automatic);
  check (read ()->stack[0].params.as<ops::flip_settings> ().value
         == automatic);
  check (read ()->stack[1].params.as<crop_settings> () == crop);
  check (history.undo () && va ().head == turned);
  check (history.undo () && va ().head == revision);
  check (history.redo () && va ().head == turned);
  const auto plain
      = duplicate_versions (store, events, std::array{ a }, false);
  auto fresh = plain.places.begin ()->first;
  check (find_version (store, fresh)->head == initial);
  history.record (plain);

  auto meta = [&] (version_id id) { return effective_metadata (store, id); };
  change_facts (store, events, std::array{ a },
                { .rating = 4,
                  .rejected = true,
                  .labels = { { 2, true } },
                  .tags = { { "a", true } },
                  .metadata = { { "title", "town" },
                                { "gps", "1,2" },
                                { "version_name", "edit" },
                                { "iso", "800" } } });
  change_facts (store, events, std::array{ b },
                { .rating = 1,
                  .labels = { { 4, true } },
                  .tags = { { "b", true } },
                  .metadata = { { "artist", "me" },
                                { "version_name", "mine" },
                                { "iso", "200" } } });
  const auto baseline = read_facts (store, b);
  const metadata_classes all{ true, true, true, true, true };
  const auto paste = [&] (std::optional<version_id> source,
                          metadata_classes fields, bool replace)
    {
      history.record (transfer_metadata (store, events, std::array{ b },
                                         source, fields, replace));
      return read_facts (store, b);
    };
  auto merged = paste (a, all, false);
  check (merged.rating == 4 && merged.rejected
         && merged.tags == std::set<std::string>{ "a", "b" }
         && merged.labels == std::set{ 2, 4 });
  check (meta (b).at ("gps") == "1,2" && meta (b).at ("artist") == "me"
         && meta (b).at ("iso") == "200"
         && meta (b).at ("version_name") == "mine");
  auto replaced = paste (a, all, true);
  check (replaced.labels == std::set{ 2 }
         && replaced.tags == std::set<std::string>{ "a" }
         && !meta (b).contains ("artist"));
  check (history.undo () && read_facts (store, b) == merged && history.undo ()
         && read_facts (store, b) == baseline);
  auto cleared = paste ({}, { .tags = true, .metadata = true }, false);
  check (cleared.tags.empty () && !meta (b).contains ("artist")
         && cleared.rating == 1 && cleared.labels == baseline.labels);
  check (history.undo () && read_facts (store, b) == baseline);
  history.record (mark_monochrome (store, events, ids, true));
  check (meta (a).at ("monochrome") == "1"
         && meta (b).at ("monochrome") == "1");
  check (history.undo () && meta (a).at ("monochrome") == "0");
  auto selection = freeze_files (store, std::array{ a });
  const auto deleted = operate_files (store, events, library_action::erase,
                                      selection, {}, {});
  check (deleted.removed == std::vector{ a } && fs::exists (first));
  history.record (remove_versions (store, events, deleted.removed));
  check (!find_version (store, a) && history.undo () && va ().head == turned);
  const auto run = [&] (library_action op, fs::path to = {})
    {
      auto result = operate_files (store, events, op, selection, to, {});
      check (result.failures.empty ());
      return result;
    };
  run (library_action::cache);
  const auto away = paths.home / "away";
  fs::rename (first, away);
  turn (left);
  const auto offline = va ().head;
  check (offline != turned);
  fs::rename (away, first);
  run (library_action::uncache);
  check (va ().head == offline
         && source_locations (store, va ().source).size () == 1);
  const auto refresh = run (library_action::refresh);
  history.record (refresh_photos (store, events, refresh.refreshed));
  check (meta (a).at ("gps") == "1,2" && meta (a).at ("iso") == "800");
  fs::rename (first, away);
  cases::write_chart (first, 3);
  const auto stale = operate_files (store, events, library_action::refresh,
                                    selection, {}, {});
  check (stale.refreshed.empty () && stale.failures.size () == 1);
  check (va ().head == offline
         && va ().source != pinned_source::read (first)->id ());
  check (meta (a).at ("iso") == "800");
  fs::rename (away, first);
  run (library_action::copy, paths.output);
  const auto copied = location_versions (store, paths.output / "a.tif");
  check (copied.size () == 1
         && find_version (store, copied.front ())->head == offline);
  const auto file = paths.output / "a.tif";
  fs::rename (file, away);
  cases::write_chart (file, 4);
  auto pair = freeze_files (store, std::array{ a, copied.front () });
  auto checked_pair
      = operate_files (store, events, library_action::refresh, pair, {}, {});
  check (checked_pair.refreshed.size () == 1
         && checked_pair.failures.size () == 1);
  check (checked_pair.refreshed.front ().location == first
         && checked_pair.failures.front ().starts_with (file.string ()));
  fs::rename (away, file);
  run (library_action::copy, paths.output);
  const auto later = location_versions (store, file);
  check (later.size () == 2
         && read_place (store, later.back ())->leader == copied.front ());
  const auto renamed = paths.home / "renamed.tif";
  run (library_action::rename, renamed);
  check (!fs::exists (first) && version_location (store, a) == renamed
         && version_location (store, fresh) == renamed);
  selection = freeze_files (store, std::array{ a });
  run (library_action::move, paths.output);
  check (version_location (store, a) == paths.output / "renamed.tif");
  const auto refused = operate_files (
      store, events, library_action::trash,
      freeze_files (store, std::array{ b }), {}, {}, {},
      [] (const fs::path &) { throw std::runtime_error ("refused"); });
  check (refused.remaining.size () == 1 && refused.failures.size () == 1
         && fs::exists (second) && find_version (store, b));
}
