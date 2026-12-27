/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"
#include "ir/edit_codec.h"

namespace dt
{
enum class browse_sort
{
  filename,
  capture_time,
  imported,
  changed,
  exported,
  printed,
  rating,
  id,
  color,
  group,
  path,
  custom,
  title,
  description,
  aspect_ratio,
  shuffle
};

struct sort_key
{
  browse_sort key;
  bool descending = false;
  bool operator== (const sort_key &) const = default;
};

enum class collection_property
{
  film_roll,
  folder,
  filename,
  camera,
  lens,
  aperture,
  exposure,
  focal_length,
  iso,
  day,
  time,
  imported,
  changed,
  exported,
  printed,
  geotagging,
  aspect_ratio,
  tag,
  color,
  metadata,
  grouping,
  local_copy,
  history,
  module,
  order,
  rating_range,
  search,
  rating,
  white_balance,
  flash,
  exposure_program,
  metering_mode,
  group_id,
  exposure_bias,
  duplicates,
  month,
  dimensions
};
enum class comparison
{
  equal,
  different,
  less,
  at_most,
  greater,
  at_least,
  between,
  contains,
  pattern,
  subtree,
  descendants,
  missing,
  present
};
enum class rule_join
{
  intersect,
  unite,
  exclude
};

struct collection_test
{
  collection_property property;
  comparison op = comparison::equal;
  std::string value{}, upper{}, key{};
  bool operator== (const collection_test &) const = default;
};

struct collection_rule
{
  std::variant<collection_test, std::vector<collection_rule>> condition;
  rule_join mode = rule_join::intersect;
  bool disabled = false, pinned = false;
  bool operator== (const collection_rule &) const = default;
};

struct browse_query
{
  bool hide_rejected = false;
  int minimum_rating = 0;
  std::string tag{};
  std::optional<int> label{};
  std::int64_t region = 0;
  browse_sort sort = browse_sort::id;
  bool descending = false;
  bool group_sources = false;
  std::vector<collection_rule> rules{}, filters{};
  std::vector<sort_key> then{};
  std::uint32_t seed = 0;
  std::optional<sort_key> previous{};
  bool operator== (const browse_query &) const = default;
};

struct browse_row
{
  version_id id;
  source_id source;
  std::optional<revision_id> head;
  int rating;
  bool rejected;
  std::size_t group_size = 1;
  bool expanded = false;
  std::string filename{};
  std::filesystem::path path{};
  std::set<int> labels{};
  std::int64_t group{};
  version_id leader{};
  bool edited = false;
};

using edit_reader = decltype (&decode_edit);
std::vector<browse_row> collect (catalog_store &store,
                                 const browse_query &query, edit_reader read);
using collection_counts = std::map<std::string, std::size_t>;
collection_counts count_values (catalog_store &store,
                                const browse_query &query,
                                collection_property property,
                                std::string_view key = {},
                                edit_reader read = decode_edit);
collection_test parse_rule (collection_property property,
                            std::string_view text, std::string key = {});
std::string rule_text (const collection_test &test);
std::string encode_collection (const browse_query &query);
browse_query decode_collection (std::string_view text);

struct film_roll
{
  std::filesystem::path folder;
  bool recursive;
  std::map<std::filesystem::path, source_id> files;
  std::vector<version_id> versions;
  bool operator== (const film_roll &) const = default;
};
film_roll read_roll (catalog_store &store, const std::filesystem::path &folder,
                     bool recursive = false);
bool remove_roll (catalog_store &store, edit_events &events,
                  const film_roll &roll, facts_change *removed = nullptr);
bool relink_roll (catalog_store &store, edit_events &events,
                  const film_roll &roll,
                  const std::filesystem::path &destination);
}
