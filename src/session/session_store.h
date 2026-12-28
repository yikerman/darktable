/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/revision.h"
#include "session/edit_session.h"

namespace dt
{
struct save_snapshot
{
  session_id session;
  version_info expected;
  edit_session::snapshot root;
  revision_resources resources;
  std::optional<reset_origin> reset{};
  std::optional<revision_id> opening_initial{};
  bool change_initial = false;
};

// both are safe on any thread with its own store.
// empty if the version was changed elsewhere or removed
std::optional<version_info> commit_save (catalog_store &store,
                                         const save_snapshot &saved);
// also keeps an edit that lost its version to another writer, as a new
// version. empty if the version was removed: a save never brings back a
// photograph
std::optional<version_info> save_apart (catalog_store &store,
                                        const save_snapshot &saved);

struct document_data
{
  version_info version;
  valid_edit root;
  revision_resources resources;
  std::optional<revision_id> initial{};
};

document_data read_document (catalog_store &store, version_id id);

class document_session
{
public:
  explicit document_session (document_data data);
  static document_session open (catalog_store &store, version_id id);
  const version_info &
  version () const
  {
    return binding;
  }
  bool dirty () const;
  // a completed change is not in the catalog. a running gesture does not count
  bool unsaved () const;
  save_snapshot capture_save () const;
  // for the changes that follow. an asset is saved once an edit uses it
  asset_id own (pinned_asset asset);
  // publishes what the catalog now holds
  bool acknowledge (const save_snapshot &saved, const version_info &stored,
                    edit_events &events);
  // the version was removed, so nothing is left to save
  void
  abandon ()
  {
    durable = editor.accepted ();
    durable_reset = editor.initial_after_reset ();
  }
  // safe to leave only if the session is still clean after notifying observers
  [[nodiscard]] bool save (catalog_store &store, edit_events &events);

  edit_session editor;
  revision_resources resources;

private:
  bool differs (const valid_edit &live) const;
  version_info binding;
  std::optional<revision_id> opening_initial;
  std::optional<reset_origin> durable_reset;
  std::optional<valid_edit> durable; // what the catalog holds
};
}
