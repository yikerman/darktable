/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/local_copy.h"
#include "catalog/photo_groups.h"
#include "ops/overlay/settings.h"
#include "session/catalog_history.hpp"
#include "session/jobs/library_jobs.hpp"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <fstream>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile profile;
  catalog_store store (profile.database);
  edit_events events;
  auto import = [&] (const char *name)
    {
      auto file = profile.home / name;
      std::ofstream (file) << name;
      return import_source (store, events, file);
    };
  const auto a = import ("a"), b = import ("b"), c = import ("c");
  const auto first = duplicate_version (store, events, a);
  auto change = group_selection (store, events, std::array{ first, c });
  check (!grouped (store, a) && read_place (store, c)->leader == first
         && read_place (store, first)->leader == first);
  check (undo_facts (store, events, change) && grouped (store, a)
         && !grouped (store, c));
  change = group_selection (store, events, std::array{ b, c }, first);
  check (read_place (store, b)->leader == a
         && read_place (store, c)->leader == a);
  check (undo_facts (store, events, change));
  const auto save = [&] (version_id id, std::optional<revision_id> layer = {})
    {
      const auto version = *find_version (store, id);
      edit e{};
      e.source = version.source;
      revision_resources resources;
      resources.originals.emplace (
          version.source, pinned_source::read (*version_location (store, id)));
      if (layer)
        {
          auto child = load_owned_revision (store, *layer);
          resources.revisions = child.resources.revisions;
          resources.revisions.emplace (*layer, child.root);
          resources.originals.merge (child.resources.originals);
          e.stack.push_back ({ { 1 }, overlay_settings{ *layer, {} } });
        }
      return save_revision (store, events, version, cases::valid (e),
                            resources)
          .value ();
    };
  const auto bottom = save (b), middle = save (c, bottom),
             top = save (a, middle);
  const auto source = find_version (store, b)->source;
  const auto path = *version_location (store, b);
  make_local_copy (store, events, source);
  const auto cache = source_locations (store, source).back ().path;
  auto erase = [&] (const retained_work *undo = nullptr)
    {
      return operate_files (store, events, library_action::erase,
                            freeze_files (store, std::array{ b }), {}, {}, {},
                            {}, undo);
    };
  check (remove_version (store, events, c));
  check (erase ().failures.size () == 1 && fs::exists (path)
         && fs::exists (cache));
  check (
      load_revision (store, top).resources.originals.at (source).has_value ());
  auto photo = load_owned_revision (store, top);
  save_style (store, "overlay", cases::fragment (*photo.root),
              photo.resources);
  auto plain = save (a);
  check (erase ().failures.size () == 1 && fs::exists (path));
  check (remove_style (store, "overlay"));
  catalog_history history (store, events);
  history.record (style_change{
      { { { a, find_version (store, a)->source, top }, plain } } });
  auto undo = history.retained ();
  check (erase (&undo).failures.size () == 1 && fs::exists (path));
  const auto alternative = profile.output / "other";
  auto copy
      = plan_file_op (store, source, file_operation::copy, path, alternative);
  check (execute_file_op (store, events, copy) == file_state::complete);
  auto permitted
      = plan_file_op (store, source, file_operation::erase, path, {},
                      file_purpose::file, std::array{ b }, &undo);
  check (reconcile_file_op (store, events, permitted.id)
         == file_state::unchanged);
  fs::remove (alternative);
  check (erase (&undo).failures.size () == 1);
  catalog_history latest (store, events);
  const auto duplicate = duplicate_version (store, events, b);
  latest.record (
      change_facts (store, events, std::array{ first }, { .rating = 1 }));
  latest.record (
      change_facts (store, events, std::array{ a, b }, { .rating = 2 }));
  latest.record (attach_tag (store, events, std::array{ a, b }, "both"));
  latest.record (group_selection (store, events, std::array{ b, a }));
  latest.record (remove_versions (store, events, std::array{ a, duplicate }));
  latest.record (
      change_facts (store, events, std::array{ first, b }, { .rating = 5 }));
  check (latest.undo ());
  const auto result = erase ();
  check (result.failures.empty () && !fs::exists (path) && !fs::exists (cache)
         && !find_version (store, b));
  check (result.retired == std::vector{ b, duplicate });
  latest.forget (result.retired);
  check (!find_version (store, duplicate));
  check (latest.undo () && find_version (store, a)
         && read_place (store, a)->leader == a);
  check (latest.undo () && read_place (store, first)->leader == a);
  check (latest.undo () && read_facts (store, a).tags.empty ());
  check (latest.undo () && read_facts (store, a).rating == 0
         && read_facts (store, first).rating == 1);
  check (latest.undo () && !latest.can_undo ()
         && !find_version (store, duplicate)
         && read_facts (store, first).rating == 0);
  check (latest.redo () && latest.redo () && read_facts (store, a).rating == 2
         && read_facts (store, first).rating == 1 && !find_version (store, b));
  check (latest.redo () && read_facts (store, a).tags.contains ("both"));
  check (latest.redo () && latest.redo () && latest.redo ()
         && !latest.can_redo () && !find_version (store, a)
         && read_facts (store, first).rating == 5);
  const auto victim = import ("victim");
  fs::path occupant;
  auto watch = events.subscribe (
      [&] (const edit_event &)
        {
          const auto pending = pending_file_ops (store);
          if (!pending.empty ())
            {
              occupant = pending.front ().staged.parent_path () / "unrelated";
              std::ofstream (occupant) << "keep";
            }
        });
  const auto incomplete
      = operate_files (store, events, library_action::erase,
                       freeze_files (store, std::array{ victim }), {}, {});
  check (incomplete.failures.size () == 1 && incomplete.remaining.empty ()
         && incomplete.retired == std::vector{ victim }
         && fs::exists (occupant));
  fs::remove (occupant);
  check (recover_file_ops (store, events).empty ());
  cases::check_groups (store);
}
