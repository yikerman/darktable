/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_source.h"
#include "codecs/camera_facts.h"

#include <functional>
#include <set>

namespace dt
{
using metadata_patch = std::map<std::string, std::optional<std::string>>;

struct version_facts
{
  int rating = 0;
  bool rejected = false;
  std::set<int> labels;
  std::set<std::string> tags;
  metadata_fields metadata;
  bool operator== (const version_facts &) const = default;
};

struct facts_patch
{
  std::optional<int> rating{};
  std::optional<bool> rejected{};
  std::map<int, bool> labels{};
  std::map<std::string, bool> tags{};
  // an empty text clears a value of the original, no text returns to it
  metadata_patch metadata{};
};

// adds everything described to a photograph
facts_patch as_patch (const version_facts &facts);

// the place of a photograph in the library
struct version_place
{
  std::int64_t group;
  version_id leader;
  std::optional<std::string> position; // unset until moved in the custom order
  bool operator== (const version_place &) const = default;
};

bool valid_tag_name (std::string_view name);

// levels of the name are separated by |
struct tag_definition
{
  std::string name;
  bool category = false, is_private = false;
  std::set<std::string> synonyms{};
  bool operator== (const tag_definition &) const = default;
};

// the complete records an action has changed. a missing place means that the
// photograph is not in the library, a missing tag that it does not exist
struct facts_change
{
  template <typename T> struct delta
  {
    T before, after;
  };
  std::map<version_id, delta<version_facts>> versions;
  std::map<source_id, delta<metadata_fields>> sources;
  std::map<version_id, delta<std::optional<version_place>>> places;
  std::map<std::int64_t, delta<std::optional<tag_definition>>> tags;
  bool
  empty () const
  {
    return versions.empty () && sources.empty () && places.empty ()
           && tags.empty ();
  }
};

// undoing the inverse repeats the action
facts_change inverse (facts_change change);

version_facts read_facts (catalog_store &store, version_id version);
// the facts of the original alone, and with the corrections of the version
metadata_fields read_metadata (catalog_store &store, source_id source);
metadata_fields effective_metadata (catalog_store &store, version_id version);
std::optional<version_place> read_place (catalog_store &store,
                                         version_id version);

facts_change change_facts (catalog_store &store, edit_events &events,
                           std::span<const version_id> targets,
                           const facts_patch &patch);
// restores every record exactly, or changes nothing if a later write has
// superseded one of them. only a tag that other photographs use by now stays
bool undo_facts (catalog_store &store, edit_events &events,
                 facts_change change);

struct catalog_tag
{
  std::int64_t id;
  std::string name;
};

struct listed_tag
{
  std::int64_t id;
  tag_definition tag;
  std::int64_t photographs;
};

std::vector<catalog_tag> suggest_tags (catalog_store &store,
                                       std::string_view match);
std::vector<listed_tag> list_tags (catalog_store &store);
facts_change attach_tag (catalog_store &store, edit_events &events,
                         std::span<const version_id> targets,
                         std::string_view name,
                         const std::optional<catalog_tag> &parent = {});
// create or replace definitions by name
facts_change define_tags (catalog_store &store, edit_events &events,
                          std::span<const tag_definition> tags);
// rename a tag with everything below it. photographs of a tag whose new name
// exists move to that one, but only if merging is allowed
std::optional<facts_change> move_tag (catalog_store &store,
                                      edit_events &events,
                                      std::string_view from,
                                      std::string_view to, bool merge = false);
facts_change delete_tags (catalog_store &store, edit_events &events,
                          std::span<const std::string> names);

// named presets of a panel, such as collections or export settings. the owner
// of the kind defines the text. no value removes the name
void save_setting (catalog_store &store, std::string_view kind,
                   std::string_view name,
                   const std::optional<std::string> &value);
void save_setting (catalog_write &tx, std::string_view kind,
                   std::string_view name,
                   const std::optional<std::string> &value);
std::map<std::string, std::string> saved_settings (catalog_store &store,
                                                   std::string_view kind);

namespace catalog_detail
{
void change_version (catalog_write &tx, version_id id,
                     const facts_patch &patch, facts_change &change);

struct record_scope
{
  std::set<source_id> sources{};
  std::set<version_id> versions{}, places{};
  std::set<std::int64_t> tags{};
};

// the difference an action makes to these records. it adds the records that it
// creates to the scope itself
facts_change observe (catalog_write &tx, record_scope &scope,
                      const std::function<void ()> &action);
void write_source (catalog_write &tx, source_id source,
                   const metadata_fields &fields);
void define (catalog_write &tx, const tag_definition &tag);
void publish (catalog_write &tx, edit_events &events,
              const facts_change &change);
}
}
