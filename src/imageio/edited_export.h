/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "control/jobs/pinned_export.h"

namespace dt
{
enum class file_status { delivered, skipped, failed, unknown };

struct file_result
{
  file_status status;
  std::optional<source_id> content{};
  std::string message{};
};

// cancellation can throw job_canceled only before atomic publication
file_result deliver_file(const pinned_export &job, std::stop_token stop = {});
file_result reconcile_file(const std::filesystem::path &path, file_result result);
}
