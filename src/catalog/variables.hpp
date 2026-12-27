/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"

#include <array>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace dt
{
inline constexpr std::array label_colors{ 0xc12b2b, 0xf1ae12, 0x2ab62a,
                                          0x4082bd, 0xae2dae };

std::string format_exposure (float seconds);
std::string pretty_coordinate (double degrees, bool latitude);

struct tag_options
{
  bool omit_hierarchy = false, include_private = false, synonyms = false;
  // thumbnails may show private categories without exporting them
  bool local_categories = false;
  bool operator== (const tag_options &) const = default;
};

struct variable_environment
{
  std::string time, username, home, pictures, desktop; // ISO 8601 session time
  bool operator== (const variable_environment &) const = default;
};

variable_environment capture_environment ();

struct output_variables
{
  std::filesystem::path path{};
  metadata_fields metadata{};
  std::string jobcode{}, export_extension{};
  unsigned sequence = 0, conflict = 0;

  version_id id{}, next_id{ 1 };
  std::size_t version = 0;
  bool multiple = false;
  int stars = 0;
  std::set<int> labels{};
  std::set<std::string> local_tags{}, flat_tags{}, hierarchical_tags{};
  std::string sidecar{}, workspace{};
  bool pretty_location = true, milliseconds = false, opencl = false,
       html_newline = false;

  // resolved sizes from the render plan override the original dimensions
  struct size
  {
    int width = 0, height = 0;
    bool operator== (const size &) const = default;
  };
  size maximum{}, crop{}, exported{};
  variable_environment environment = capture_environment ();
  bool operator== (const output_variables &) const = default;
};

output_variables capture_variables (catalog_store &store, version_id id,
                                    tag_options options = {});

enum class variable_context
{
  filename,
  text,
  markup
};

std::string expand_variables (std::string_view pattern,
                              const output_variables &variables,
                              variable_context context);

// CATEGORY_EACH variables sharing a category walk the same tag. Independent
// categories multiply, with a length_error above 1024 combinations
std::vector<std::string> expand_paths (std::string_view pattern,
                                       const output_variables &variables);
}
