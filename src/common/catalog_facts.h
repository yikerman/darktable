/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/catalog_source.h"

#include <map>
#include <set>
#include <string_view>

namespace dt
{
using metadata_fields = std::map<std::string, std::string>;
using metadata_patch = std::map<std::string, std::optional<std::string>>;

struct version_facts
{
  int rating = 0;
  bool rejected = false;
  std::set<int> labels;
  std::set<std::string> tags;
  metadata_fields metadata;
  bool operator==(const version_facts &) const = default;
};

struct facts_patch
{
  std::optional<int> rating{};
  std::optional<bool> rejected{};
  std::map<int, bool> labels{};
  std::map<std::string, bool> tags{};
  metadata_patch metadata{}, source_metadata{};
};

struct facts_change
{
  template<typename T> struct delta { T before, after; };
  std::map<version_id, delta<version_facts>> versions;
  std::map<source_id, delta<metadata_fields>> sources;
};

struct catalog_tag
{
  std::int64_t id;
  std::string name;
};

std::vector<catalog_tag> suggest_tags(catalog_store &store, std::string_view match);
facts_change attach_tag(catalog_store &store, edit_events &events, std::span<const version_id> targets,
                        std::string_view name, const std::optional<catalog_tag> &parent = {});

version_facts read_facts(catalog_store &store, version_id version);
metadata_fields read_metadata(catalog_store &store, source_id source);
facts_change change_facts(catalog_store &store, edit_events &events,
                          std::span<const version_id> targets, const facts_patch &patch);
// fail atomically if a later write has superseded any affected record
bool undo_facts(catalog_store &store, edit_events &events, const facts_change &change);

namespace catalog_detail
{
source_id change_version(catalog_write &tx, version_id id, const facts_patch &patch, facts_change &change);
}
}
