/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "control/jobs/film_jobs.hpp"
#include "control/jobs/export_batch.h"
#include "gui/desktop/transfer.h"

namespace dt
{
struct export_settings
{
  export_output output{};
  photo_delivery delivery{};
  std::string pattern = "{name}-{version}";
  std::set<std::string> metadata{};
  bool clipboard = false;
};

void show_import(GtkWindow *parent, const import_options &defaults,
                 std::function<void(local_files, import_options)> submit);
void show_export(GtkWindow *parent, const export_settings &defaults,
                 std::function<void(export_settings)> submit);
export_output file_destination(const export_settings &settings, const library_item &item,
                               const std::filesystem::path &original);
}
