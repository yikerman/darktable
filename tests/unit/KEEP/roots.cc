/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "catalog/portable.h"
#include "catalog/retention.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "session/jobs/pinned_export.h"
#include "session/session_store.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;

int
main ()
{
  cases::profile paths;
  edit_events events;
  revision_id nested, head;
  retained_work live;
  const pinned_asset mask_data (std::array<std::uint8_t, 3>{ 1, 2, 3 });
  const pinned_asset style_mask (std::array<std::uint8_t, 1>{ 4 });
  const auto original = paths.home / "original";
  std::ofstream (original) << "photograph";
  version_id a;
  {
    catalog_store store (paths.database);
    const auto b = import_source (store, events, original);
    a = duplicate_version (store, events, b);
    auto child = document_session::open (store, b);
    edit value = *child.editor.current ();
    value.stack.push_back (
        { instance_id{ 1 }, exposure_settings{}, true, mask_id{ 3 } });
    value.masks.emplace (mask_id{ 3 },
                         mask{ instance_id{ 1 }, mask_data.id () });
    child.resources.assets.emplace (mask_data.id (), mask_data);
    child.editor.apply (cases::valid (value));
    if (!child.save (store, events))
      return 1;
    nested = *child.version ().head;
    auto parent = document_session::open (store, a);
    auto next = *parent.editor.current ();
    next.stack.push_back (
        { instance_id{ 9 }, overlay_settings{ nested, {} } });
    parent.resources.assets = child.resources.assets;
    parent.resources.revisions.emplace (nested, child.editor.current ());
    parent.editor.apply (cases::valid (next));
    if (!parent.save (store, events))
      return 2;
    head = *parent.version ().head;
    if (!remove_version (store, events, b))
      return 3;
    const auto pending
        = pin_export (parent.editor.current (), parent.resources,
                      { { 0, 0, 1, 1 } }, { paths.output / "pending.tif" });
    live.keep (pending.request->closure.resources);
    value.masks.at (mask_id{ 3 }).value = style_mask.id ();
    revision_resources style;
    style.assets.emplace (style_mask.id (), style_mask);
    save_style (store, "style", cases::fragment (value), style);

    try
      {
        collect_unreachable (paths.database, {});
        return 4;
      }
    catch (const catalog_error &e)
      {
        if (e.code != SQLITE_BUSY)
          return 5;
      }
  }
  if (collect_unreachable (paths.database, {}).revisions)
    return 6;
  {
    catalog_store store (paths.database);
    const auto doc = load_revision (store, head);
    if (!doc.resources.assets.contains (mask_data.id ()))
      return 7;
    export_portable (paths.output / "package", doc, portable_originals::embed);
    if (!remove_version (store, events, a))
      return 8;
  }
  const auto first = collect_unreachable (paths.database, live);
  if (first.revisions != 1 || first.assets != 0)
    return 9;
  {
    catalog_store store (paths.database);
    if (!load_revision (store, nested)
             .resources.assets.contains (mask_data.id ()))
      return 10;
  }
  const auto child = fork ();
  if (!child)
    {
      catalog_store store (paths.database);
      _exit (0);
    }
  int status;
  if (child < 0 || waitpid (child, &status, 0) != child || status != 0)
    return 11;
  const auto last = collect_unreachable (paths.database, {});
  if (last.revisions != 1 || last.assets != 1)
    return 12;
  {
    catalog_store store (paths.database);
    if (!load_style (store, "style")
             .resources.assets.contains (style_mask.id ()))
      return 13;
    const auto imported
        = import_portable (store, events, paths.output / "package");
    if (!remove_version (store, events, imported.version))
      return 14;
  }
  collect_unreachable (paths.database, {});
  catalog_store store (paths.database);
  if (!statement (store,
                  "SELECT 1 FROM embedded_originals JOIN assets ON source=id")
           .step ())
    return 15;
}
