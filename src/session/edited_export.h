/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/pinned_export.h"

#include <functional>
#include <set>

namespace dt
{
struct decoded_image;

enum class file_status
{
  delivered,
  skipped,
  failed,
  unknown
};

struct file_result
{
  file_status status;
  std::optional<source_id> content{};
  std::string message{};
};

bool format_available (export_format format);
// throws before decoding or opening any output when the captured choices
// conflict
void validate_export (const pinned_export &job);

// cancellation can throw job_canceled only before atomic publication
file_result deliver_file (const pinned_export &job, std::stop_token stop = {});
file_result deliver_decoded (const pinned_export &job,
                             const decoded_image &input,
                             std::stop_token stop = {});
file_result reconcile_file (const std::filesystem::path &path,
                            file_result result);

namespace detail
{
// replacement requires a frozen set of originals to protect
file_result publish_file (const std::filesystem::path &path,
                          std::stop_token stop,
                          const std::function<void (int)> &write,
                          const std::set<source_id> *replace = nullptr);
}
}
