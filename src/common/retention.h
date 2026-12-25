/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/catalog_facts.h"
#include "common/edit_style.h"
#include "control/jobs/pinned_export.h"
#include "develop/session_store.h"

namespace dt
{
struct retained_work
{
  std::set<revision_id> revisions;
  std::set<asset_id> assets;
  std::set<version_id> versions; // removed ones that an undo can bring back

  void keep(const revision_resources &resources);
  void keep(const document_session &session);
  void keep(const style_change &undo);
  void keep(const facts_change &undo);
  void keep(const pinned_export &job) { keep(job.request->closure.resources); }
};

struct reclaimed
{
  std::int64_t revisions, assets, versions;
};

// needs the workspace to itself. run it each time a catalog is opened, before
// any session, reader or worker, with no live work: nothing survived the last
// process except the catalog. at any other time pass the union of all snapshots
// that the application still owns. original files are never collected, and an
// interrupted run changes nothing.
//
// a revision stays while it is the head or the initial edit of a photograph in
// the library, or while a style, a handoff, the live work or another revision
// that stays refers to it. so of the many revisions that automatic saving
// makes, only the latest and the initial one remain. a removed photograph goes
// for good unless the live work can bring it back.
reclaimed collect_unreachable(const std::filesystem::path &catalog, const retained_work &live);
}
