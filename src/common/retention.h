/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/edit_style.h"
#include "control/jobs/pinned_export.h"
#include "develop/session_store.h"

namespace dt
{
struct retained_work
{
  std::set<revision_id> revisions;
  std::set<asset_id> assets;

  void keep(const revision_resources &resources);
  void keep(const document_session &session);
  void keep(const style_change &undo);
  void keep(const pinned_export &job) { keep(job.request->closure.resources); }
};

struct reclaimed
{
  std::int64_t revisions, assets;
};

// offline maintenance. pass the union of all snapshots still owned by the
// application after closing its readers. original files are never collected.
reclaimed collect_unreachable(const std::filesystem::path &catalog, const retained_work &live);
}
