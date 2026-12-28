/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include <fstream>

using namespace dt;

int
main ()
{
  cases::profile paths;
  const auto a = paths.home / "test.tif", b = paths.home / "test.dng";
  cases::write_chart (a);
  cases::write_bayer (b);
  catalog_store store (paths.database), other (paths.database);
  edit_events events;
  const std::array prepared{ prepare_import (a), prepare_import (b) };
  std::vector<catalog_change> changes;
  auto listener = events.subscribe (
      [&] (const edit_event &e)
        {
          const auto &change = std::get<catalog_change> (e);
          for (auto id : change.versions)
            if (!read_item (other, id).version.head)
              throw std::logic_error ("early notification");
          changes.push_back (change);
        });

  auto collision = prepared;
  collision[1].location = a;
  try
    {
      import_photos (store, events, collision);
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }
  browse_session session;
  session.refresh (other);
  if (!changes.empty () || session.size ())
    return 2;
  const auto ids = import_photos (store, events, prepared);
  if (ids.size () != 2 || changes.size () != 1 || changes[0].versions != ids)
    return 3;
  if (import_photos (store, events, prepared) != ids || changes.size () != 1)
    return 4;
  {
    auto cached = read_item (other, ids[1]);
    if (cached.source_metadata.at ("model") != "test camera")
      return 5;
    cached.facts.rating = 4;
    cached.source_metadata.clear ();
  }
  if (read_item (other, ids[1]).facts.rating != 1 || changes.size () != 1)
    return 6;
  const auto copy = duplicate_version (store, events, ids[1]);
  change_facts (store, events, ids,
                { .rating = 2, .tags = { { "mono", true } } });
  if (read_item (other, copy).facts.rating != 1
      || read_item (other, ids[1]).facts.rating != 2)
    return 7;
  edit fragment{};
  fragment.stack = { { instance_id{ 7 }, exposure_settings{ 2 } } };
  save_style (store, "push", cases::fragment (fragment));
  const auto style = load_style (other, "push");
  const auto frozen = freeze_style_targets (store, { 1, ids });
  auto batch = apply_style (store, events, frozen, style);
  if (!batch || batch->updates.size () != 2 || changes.size () != 4)
    return 8;
  if (apply_style (other, events, frozen, style) || changes.size () != 4)
    return 9;
  const auto raw = load_revision (other, batch->updates[1].after);
  if (raw.root->input.kind != input_kind::bayer
      || !std::ranges::any_of (
          raw.root->stack, [] (const instance &item)
            { return item.params.is<demosaic_settings> (); })
      || raw.root->stack.back ().params.as<exposure_settings> ().ev != 2)
    return 10;
  if (!undo_style (store, events, *batch))
    return 11;

  const auto next = paths.output / "moved.dng";
  const auto source = frozen[1].source;
  auto move = plan_file_op (store, source, file_operation::move, b, next);
  apply_file_op (move);
  std::ofstream (b) << "different bytes";
  if (!recover_file_ops (store, events).empty ()
      || !std::filesystem::exists (b)
      || !std::holds_alternative<resolved_source> (
          resolve_source (other, source)))
    return 12;
  if (changes.back ().versions != std::vector{ ids[1], copy })
    return 13;
}
