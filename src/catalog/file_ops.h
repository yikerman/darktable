/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_source.h"
#include <stop_token>

namespace dt
{
enum class file_operation
{
  move,
  copy,
  erase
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
};

// one explicit physical source location. no version or revision is removed
file_intent plan_file_op (catalog_store &store, source_id source,
                          file_operation operation,
                          const std::filesystem::path &from,
                          const std::filesystem::path &to = {});

// submit once after planning. after completion, cancellation or a crash,
// only reconcile. never resubmit a recovered intent against the old path.
void apply_file_op (const file_intent &intent, std::stop_token stop = {});

// publish a new import without enrolling the removable source location
void copy_original (const std::filesystem::path &destination,
                    const pinned_source &source, std::stop_token stop = {});
std::vector<file_intent> pending_file_ops (catalog_store &store);
file_state reconcile_file_op (catalog_store &store, edit_events &events,
                              std::int64_t id);
}
