/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_source.h"
#include <functional>
#include <stop_token>

namespace dt
{
struct retained_work;
enum class file_operation
{
  move,
  copy,
  erase
};
enum class file_purpose
{
  file,
  local,
  trash
};
enum class file_state
{
  complete,
  unchanged,
  copied,
  conflict,
  absent
};

struct file_intent
{
  std::int64_t id;
  source_id source;
  file_operation operation;
  std::filesystem::path from, to, staged;
  file_purpose purpose = file_purpose::file;
  std::optional<std::pair<std::int64_t, std::int64_t>> identity{};
  std::optional<bool> keep_source{};
};

// targets are optional for ordinary physical file operations. for a library
// copy or deletion they name the versions to duplicate or retire on success
file_intent plan_file_op (catalog_store &store, source_id source,
                          file_operation operation,
                          const std::filesystem::path &from,
                          const std::filesystem::path &to = {},
                          file_purpose purpose = file_purpose::file,
                          std::span<const version_id> targets = {},
                          const retained_work *undo = nullptr);

// call before retiring the cache of a file about to be deleted
bool last_location (catalog_store &store, source_id source,
                    const std::filesystem::path &path,
                    std::span<const version_id> targets,
                    const retained_work *undo);
// a new target at an already occupied location must match the enrolled bytes
bool copy_existing (catalog_store &store, edit_events &events,
                    source_id source, const std::filesystem::path &from,
                    const std::filesystem::path &to,
                    std::span<const version_id> targets);

// submit once after planning. after completion, cancellation or a crash,
// only reconcile. never resubmit a recovered intent against the old path.
void apply_file_op (const file_intent &intent, std::stop_token stop = {});

// trash needs an acknowledgement from the desktop. a missing file on
// restart alone proves nothing about whether the trash received it
using trash_handler = std::function<void (const std::filesystem::path &)>;
file_state execute_file_op (catalog_store &store, edit_events &events,
                            const file_intent &intent,
                            std::stop_token stop = {},
                            const trash_handler &trash = {});

// publish a new import without enrolling the removable source location
void copy_original (const std::filesystem::path &destination,
                    const pinned_source &source, std::stop_token stop = {});
std::vector<file_intent> pending_file_ops (catalog_store &store);
file_state reconcile_file_op (catalog_store &store, edit_events &events,
                              std::int64_t id);
}
