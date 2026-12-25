/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/catalog_store.h"
#include "common/source.h"
#include "control/edit_events.h"

namespace dt
{
struct version_info
{
  version_id id;
  source_id source;
  std::optional<revision_id> head;
};

std::optional<version_info> find_version(catalog_store &store, version_id id);
struct source_location
{
  std::filesystem::path path;
  bool offline; // a cached copy rather than the primary original
};

// primary locations first
std::vector<source_location> source_locations(catalog_store &store, source_id source);
std::variant<resolved_source, source_error> resolve_source(catalog_store &store, source_id source);

// import adds a verified location and returns the oldest active version of the content
version_id import_source(catalog_store &store, edit_events &events, const std::filesystem::path &path);
version_id duplicate_version(catalog_store &store, edit_events &events, version_id id,
                             bool copy_edit = true);
bool remove_version(catalog_store &store, edit_events &events, version_id id);

// an empty old_path binds an original that has no primary location yet
bool relink_source(catalog_store &store, edit_events &events, source_id source,
                   const std::filesystem::path &old_path, const std::filesystem::path &new_path);
}
