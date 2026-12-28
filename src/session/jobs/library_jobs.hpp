/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/library.h"
#include "ops/flip/settings.h"

namespace dt
{
struct metadata_classes
{
  bool ratings = false, colors = false, tags = false, geotags = false,
       metadata = false;
};

// without a source clear the chosen classes
facts_change transfer_metadata (catalog_store &store, edit_events &events,
                                std::span<const version_id> ids,
                                std::optional<version_id> source,
                                metadata_classes fields, bool overwrite);
facts_change mark_monochrome (catalog_store &store, edit_events &events,
                              std::span<const version_id> ids,
                              bool monochrome);

style_change rotate_photos (catalog_store &store, edit_events &events,
                            std::span<const version_info> targets,
                            ops::orientation turn, std::stop_token stop = {});

enum class library_action
{
  move,
  copy,
  rename,
  trash,
  erase,
  cache,
  uncache,
  refresh
};

struct file_selection
{
  source_id source;
  std::filesystem::path path;
  std::vector<version_id> versions;
  bool shared;
  bool permanent = false;
};

using library_selection = std::vector<file_selection>;
library_selection freeze_files (catalog_store &store,
                                std::span<const version_id> ids);

struct library_result
{
  std::vector<version_id> removed, retired;
  std::vector<photo_import> refreshed;
  std::vector<std::filesystem::path> replaced;
  std::vector<std::string> failures;
  std::set<std::filesystem::path> empty_folders;
  // deleting stops at the first refusal. the first item is the failed file
  library_selection remaining;
};

library_result operate_files (
    catalog_store &store, edit_events &events, library_action action,
    const library_selection &files, const std::filesystem::path &destination,
    std::stop_token stop,
    const std::function<void (std::size_t, std::size_t)> &progress = {},
    const trash_handler &trash = {}, const retained_work *undo = nullptr);

void trash_file (const std::filesystem::path &path);
void remove_empty_folders (const std::set<std::filesystem::path> &folders);
}
