/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/variables.hpp"
#include "core/bound_target.h"
#include "core/interpolation.h"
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
  bool raw_only = false, import_tags = true, original_name = false;
  std::optional<std::string> base_pattern{};
  std::map<std::filesystem::path, source_id> selected{};
  variable_environment environment = capture_environment ();
  metadata_fields
      formulas{}; // evaluated after naming, unlike literal metadata
};

// validate expressions without touching the destination or reading a camera
void check_download_names (const import_options &settings,
                           const std::filesystem::path &name);

// one card job. companions share a destination stem, independently of display
// order
struct download_batch
{
  import_options settings;
  unsigned sequence = 0;
  struct group
  {
    std::set<std::filesystem::path> extensions;
    std::filesystem::path destination;
  };
  std::map<std::filesystem::path, group> selected{};

  void select (const std::filesystem::path &remote);
  std::filesystem::path save (catalog_store &store,
                              const std::filesystem::path &remote,
                              const pinned_source &file);
};

// lowercase, with the dot
bool raw_extension (std::string_view suffix);

struct import_candidate
{
  std::filesystem::path path;
  source_id source;
  std::string modified;
  bool known;
};

struct import_listing
{
  std::vector<import_candidate> files;
  std::vector<std::string> failures;
};

import_listing
list_imports (catalog_store &catalog, const std::filesystem::path &folder,
              const import_options &settings, std::stop_token stop,
              std::span<const std::filesystem::path> preselected = {});
struct thumbnail_request;
std::shared_ptr<const thumbnail_request>
import_thumbnail (catalog_store &catalog, const import_candidate &file,
                  int extent, bound_target monitor,
                  interpolation_filters filters, std::stop_token stop,
                  const import_options &settings = {});
photo_import prepare_photo_import (const import_file &file,
                                   const import_options &settings,
                                   std::stop_token stop = {},
                                   import_assets *assets = nullptr);
std::string import_datetime (std::string value);

struct import_result
{
  std::vector<photo_import> photos;
  std::vector<std::string> failures;
  std::vector<std::filesystem::path>
      input_rolls; // ordered successful in-place inputs
  bool imported_directory = false;
};

// pass the worker's own catalog connection for new_only and reserved paths
import_result prepare_imports (
    const std::vector<std::filesystem::path> &files,
    const import_options &settings, std::stop_token stop,
    const std::function<void (std::size_t done, std::size_t total)> &progress
    = {},
    catalog_store *catalog = nullptr);
}
