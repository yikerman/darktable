/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/portable.h"
#include "catalog/retention.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "session/session_store.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile profile;
  edit_events events;
  const auto old = profile.home / "photo.tif",
             moved = profile.home / "renamed.tif";
  const auto other = profile.home / "camera.dng";
  cases::write_chart (old);
  cases::write_bayer (other);
  const auto copy = profile.output / "backup.db";
  const auto snapshot = profile.output / "snapshot";
  const auto external = profile.output / "reference";
  const pinned_asset pixels (std::array<std::uint8_t, 4>{ 1, 2, 3, 4 });
  const mask_id matte{ 2 };
  version_id a, b, camera;
  revision_id first;
  source_id original;
  retained_work live;
  {
    catalog_store store (profile.database);
    const auto imported = import_photos (
        store, events,
        std::array{ prepare_import (old), prepare_import (other) });
    a = imported[0];
    camera = imported[1];
    auto doc = document_session::open (store, a);
    original = doc.version ().source;
    auto value = *doc.editor.current ();
    value.stack
        = { { instance_id{ 1 }, exposure_settings{ 2 }, false, matte },
            { instance_id{ 2 }, exposure_settings{ -1 }, false, matte } };
    value.masks.emplace (matte, mask{ instance_id{ 1 }, pixels.id () });
    doc.resources.assets.emplace (pixels.id (), pixels);
    doc.editor.apply (cases::valid (value));
    if (!doc.save (store, events))
      return 1;
    first = doc.version ().head.value ();
    b = duplicate_version (store, events, a);
    change_facts (store, events, std::array{ a, b },
                  { .rating = 5,
                    .tags = { { "portrait", true } },
                    .metadata = { { "title", "window" } } });
    save_style (store, "soft", cases::fragment (value), doc.resources);
    auto targets = freeze_style_targets (store, { 1, { a, b } });
    const auto change
        = apply_style (store, events, targets, load_style (store, "soft"));
    if (!change)
      return 2;
    live.keep (*change);
    if (apply_style (store, events, targets, load_style (store, "soft")))
      return 3;
    export_portable (snapshot, load_revision (store, first),
                     portable_originals::embed);
    export_portable (external, load_revision (store, first),
                     portable_originals::reference);
    auto intent
        = plan_file_op (store, original, file_operation::move, old, moved);
    apply_file_op (intent);
    store.backup (copy);
  }

  fs::remove (other);
  std::ofstream (old) << "unrelated new file";
  const auto unrelated = pinned_source::read (old)->id ();
  const auto fresh = profile.home / "new";
  fs::create_directory (fresh);
  const auto database = fresh / "library.db";
  catalog_store::restore (copy, database);
  {
    catalog_store restored (database);
    if (pending_file_ops (restored).size () != 1
        || !recover_file_ops (restored, events).empty ())
      return 4;
    if (!recover_file_ops (restored, events).empty ()
        || pinned_source::read (old)->id () != unrelated)
      return 5;
    for (auto id : { a, b })
      {
        const auto item = read_item (restored, id);
        if (item.version.source != original || item.facts.rating != 5
            || !item.facts.tags.contains ("portrait")
            || item.facts.metadata.at ("title") != "window")
          return 6;
        const auto saved = load_revision (restored, *item.version.head);
        if (saved.root->stack.size () != 4 || saved.root->masks.size () != 2
            || saved.resources.originals.at (original)->id () != original
            || !saved.resources.assets.contains (pixels.id ()))
          return 7;
      }
    const auto offline = read_item (restored, camera);
    const auto raw = load_revision (restored, *offline.version.head);
    if (raw.resources.originals.at (offline.version.source)
        || raw.root->input.kind != input_kind::bayer)
      return 8;
    auto one = document_session::open (restored, a);
    auto stale = document_session::open (restored, a);
    auto next = *one.editor.current ();
    next.stack.front ().name = "new";
    one.editor.apply (cases::valid (next));
    if (!one.save (restored, events))
      return 9;
    next.stack.front ().name = "competing";
    stale.editor.apply (cases::valid (next));
    if (stale.save (restored, events) || !stale.dirty ())
      return 10;
  }
  collect_unreachable (database, live);
  catalog_store reopened (database);
  if (!load_revision (reopened, first)
           .resources.assets.contains (pixels.id ()))
    return 11;
  if (document_session::open (reopened, a)
          .editor.current ()
          ->stack.front ()
          .name
      != "new")
    return 12;

  catalog_store destination (fresh / "separate.db");
  const auto absent = import_portable (destination, events, external);
  if (absent.missing != std::vector{ original })
    return 13;
  fs::remove (moved);
  const auto embedded = import_portable (destination, events, snapshot);
  if (!embedded.missing.empty () || embedded.version == absent.version)
    return 14;
  const auto doc = load_revision (destination, embedded.head);
  if (doc.resources.originals.at (original)->id () != original
      || !doc.resources.assets.contains (pixels.id ())
      || pinned_source::read (old)->id () != unrelated)
    return 15;
}
