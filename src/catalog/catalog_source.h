/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_store.h"
#include "core/source.h"
#include "ir/edit_events.h"

namespace dt
{
struct version_info
{
  version_id id;
  source_id source;
  std::optional<revision_id> head;
};

std::optional<version_info> find_version (catalog_store &store, version_id id);
// empty for unknown content, oldest first
std::vector<version_id> source_versions (catalog_store &store,
                                         source_id source);
struct source_location
{
  std::filesystem::path path;
  bool offline; // a cached copy rather than the primary original
};

// the primary file associated with this version, independent of other copies
std::optional<std::filesystem::path> version_location (catalog_store &store,
                                                       version_id version);
std::vector<version_id> location_versions (catalog_store &store,
                                           const std::filesystem::path &path,
                                           bool include_removed = false);

// primary locations first
std::vector<source_location> source_locations (catalog_store &store,
                                               source_id source);
std::variant<resolved_source, source_error>
resolve_source (catalog_store &store, source_id source);

struct missing_original
{
  source_id source;
  std::filesystem::path path;
  bool folder; // still there, so the disk is mounted and the file is gone
};

// photographs of the library without any file. contents are not verified
std::vector<missing_original> missing_originals (catalog_store &store);

// checks a normalized primary path. import checks again in its transaction
bool can_import_at (catalog_store &store, const std::filesystem::path &path,
                    source_id source);

// import returns the oldest active version at this verified location
version_id import_source (catalog_store &store, edit_events &events,
                          const std::filesystem::path &path);
// joins the group of the original, directly after it in the custom order.
// without its edit the copy starts from the one made at import
version_id duplicate_version (catalog_store &store, edit_events &events,
                              version_id id, bool copy_edit = true);
bool remove_version (catalog_store &store, edit_events &events, version_id id);

// an empty old_path binds an original that has no primary location yet
bool relink_source (catalog_store &store, edit_events &events,
                    source_id source, const std::filesystem::path &old_path,
                    const std::filesystem::path &new_path);
}
