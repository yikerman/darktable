/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"

namespace dt
{
// Lightroom keyword lists carry categories and synonyms, but no privacy flags
std::vector<tag_definition> read_keywords (const std::filesystem::path &file);
void write_keywords (const std::filesystem::path &file,
                     std::span<const listed_tag> tags);

// missing values participate in a mixed field as the empty string
using field_values = std::map<std::string, std::set<std::string>>;
field_values selected_metadata (catalog_store &store,
                                std::span<const version_id> photos);
std::map<std::string, std::size_t>
selected_tags (catalog_store &store, std::span<const version_id> photos);

inline bool
internal_tag (std::string_view path)
{
  return path.starts_with ("darktable|");
}

std::map<std::string, std::size_t>
internal_tags (catalog_store &store, std::span<const version_id> photos);

// 100 disables associations, leaving only recently attached tags
std::set<std::string> suggested_tags (catalog_store &store,
                                      std::span<const version_id> photos,
                                      int confidence,
                                      std::span<const std::string> recent,
                                      int limit);

// absent key: no value. nullopt: more than one, including absent values
using common_values = std::map<std::string, std::optional<std::string>>;
struct selection_information
{
  common_values library, camera, corrections;
  std::optional<std::vector<std::string>> tags{ std::in_place },
      categories{ std::in_place };
};
selection_information
selected_information (catalog_store &store,
                      std::span<const version_id> photos);
}
