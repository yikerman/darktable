/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/variables.hpp"
#include "session/prepare_import.h"

#include <functional>

namespace dt
{
struct import_options
{
  dt_colorspaces_color_profile_type_t output = DT_COLORSPACE_SRGB;
  metadata_fields metadata{};
  bool recursive = false;
  bool ignore_jpeg = false;
  std::filesystem::path copy_to{};
  import_rating rating{};
  std::set<std::string> tags{};
  bool new_only = false;
  std::string jobcode = "no_name", subdirectory{};
  std::optional<std::string> filename{}; // absent keeps the original name
  variable_environment environment = capture_environment ();
};

struct import_result
{
  std::vector<photo_import> photos;
  std::vector<std::string> failures;
};

// pass the worker's own catalog connection for new_only and reserved paths
import_result prepare_imports (
    const std::vector<std::filesystem::path> &files,
    const import_options &settings, std::stop_token stop,
    const std::function<void (std::size_t done, std::size_t total)> &progress
    = {},
    catalog_store *catalog = nullptr);
}
