/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/revision.h"
#include "develop/session.h"

namespace dt
{
struct save_snapshot
{
  session_id session;
  version_info expected;
  edit_session::snapshot root;
  revision_resources resources;
};

class document_session
{
public:
  static document_session open(catalog_store &store, version_id id);
  const version_info &version() const { return binding; }
  bool dirty() const;
  save_snapshot capture_save() const;
  bool acknowledge(const save_snapshot &saved, revision_id head);
  // safe to leave only if the session is still clean after notifying observers
  [[nodiscard]] bool save(catalog_store &store, edit_events &events);

  edit_session editor;
  revision_resources resources;

private:
  document_session(version_info version, edit initial, revision_resources resources);
  version_info binding;
  edit_session::snapshot durable;
};
}
