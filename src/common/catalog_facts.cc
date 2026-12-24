/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/catalog_facts.h"
#include "common/catalog_schema/sql.h"

#include <algorithm>

namespace dt
{
static metadata_fields _metadata(statement &&rows)
{
  metadata_fields result;
  while(rows.step()) result.emplace(rows.text(0), rows.text(1));
  return result;
}

static metadata_fields _source(auto &db, source_id id)
{
  return _metadata(statement(db, "SELECT key,value FROM source_metadata WHERE source=?", id.bytes));
}

static version_facts _read(auto &db, version_id id, source_id *source = nullptr)
{
  statement info(db, "SELECT rating,rejected,source FROM versions WHERE id=? AND removed=0", id.value);
  if(!info.step()) throw std::invalid_argument("version is unavailable");
  version_facts facts;
  facts.rating = info.integer(0);
  facts.rejected = info.integer(1);
  if(source) std::ranges::copy(info.blob(2), source->bytes.begin());
  statement labels(db, "SELECT label FROM version_labels WHERE version=?", id.value);
  while(labels.step()) facts.labels.insert(labels.integer(0));
  statement tags(db, "SELECT name FROM tags JOIN version_tags ON tag=id WHERE version=?", id.value);
  while(tags.step()) facts.tags.insert(tags.text(0));
  facts.metadata = _metadata(statement(db, "SELECT key,value FROM version_metadata WHERE version=?", id.value));
  return facts;
}

version_facts read_facts(catalog_store &store, version_id id)
{
  return _read(store, id);
}

metadata_fields read_metadata(catalog_store &store, source_id id)
{
  return _source(store, id);
}

static void _write(catalog_write &tx, version_id id, const version_facts &before, const version_facts &after)
{
  if(before.rating != after.rating || before.rejected != after.rejected)
    statement(tx, "UPDATE versions SET rating=?,rejected=? WHERE id=?",
              after.rating, int(after.rejected), id.value).run();
  for(int label : before.labels)
    if(!after.labels.contains(label))
      statement(tx, "DELETE FROM version_labels WHERE version=? AND label=?", id.value, label).run();
  for(int label : after.labels)
    if(!before.labels.contains(label))
      statement(tx, "INSERT INTO version_labels(version,label) VALUES(?,?)", id.value, label).run();
  for(const auto &tag : before.tags)
    if(!after.tags.contains(tag))
      statement(tx, "DELETE FROM version_tags WHERE version=? AND tag=(SELECT id FROM tags WHERE name=?)",
                id.value, tag).run();
  for(const auto &tag : after.tags)
    if(!before.tags.contains(tag))
    {
      if(tag.empty()) throw std::invalid_argument("empty tag name");
      statement(tx, "INSERT INTO tags(name) VALUES(?) ON CONFLICT DO NOTHING", tag).run();
      statement(tx, "INSERT INTO version_tags(version,tag) SELECT ?,id FROM tags WHERE name=?",
                id.value, tag).run();
    }
  if(before.metadata != after.metadata)
  {
    statement(tx, "DELETE FROM version_metadata WHERE version=?", id.value).run();
    for(const auto &[key, value] : after.metadata)
      statement(tx, "INSERT INTO version_metadata(version,key,value) VALUES(?,?,?)",
                id.value, key, value).run();
  }
}

static void _write_source(catalog_write &tx, source_id source, const metadata_fields &after,
                          std::set<version_id> &affected)
{
  statement(tx, "DELETE FROM source_metadata WHERE source=?", source.bytes).run();
  for(const auto &[key, value] : after)
    statement(tx, "INSERT INTO source_metadata(source,key,value) VALUES(?,?,?)", source.bytes, key, value).run();
  statement rows(tx, "SELECT id FROM versions WHERE source=? AND removed=0", source.bytes);
  while(rows.step()) affected.insert(version_id{rows.integer(0)});
}

static void _patch(metadata_fields &fields, const metadata_patch &changes)
{
  for(const auto &[key, value] : changes)
  {
    if(key.empty()) throw std::invalid_argument("missing metadata key");
    if(value) fields[key] = *value;
    else fields.erase(key);
  }
}

static void _membership(auto &items, const auto &changes)
{
  for(const auto &[key, enabled] : changes)
    if(enabled) items.insert(key);
    else items.erase(key);
}

static void _publish(catalog_write &tx, edit_events &events, const std::set<version_id> &affected)
{
  tx.commit();
  if(!affected.empty()) events.publish(catalog_change{{affected.begin(), affected.end()}});
}

source_id catalog_detail::change_version(catalog_write &tx, version_id id,
                                         const facts_patch &patch, facts_change &change)
{
  source_id source;
  auto before = _read(tx, id, &source);
  auto after = before;
  if(patch.rating) after.rating = *patch.rating;
  if(patch.rejected) after.rejected = *patch.rejected;
  _membership(after.labels, patch.labels);
  _membership(after.tags, patch.tags);
  _patch(after.metadata, patch.metadata);
  if(before != after)
  {
    _write(tx, id, before, after);
    change.versions.emplace(id, facts_change::delta<version_facts>{std::move(before), std::move(after)});
  }
  return source;
}

static facts_change _change(catalog_write &tx, edit_events &events,
                            std::span<const version_id> targets, const facts_patch &patch)
{
  facts_change change;
  std::set<version_id> affected;
  std::set<source_id> sources;
  for(auto id : std::set<version_id>(targets.begin(), targets.end()))
  {
    const auto source = catalog_detail::change_version(tx, id, patch, change);
    if(change.versions.contains(id)) affected.insert(id);
    if(!patch.source_metadata.empty()) sources.insert(source);
  }
  for(auto source : sources)
  {
    auto before = _source(tx, source);
    auto after = before;
    _patch(after, patch.source_metadata);
    if(before == after) continue;
    _write_source(tx, source, after, affected);
    change.sources.emplace(source, facts_change::delta<metadata_fields>{std::move(before), std::move(after)});
  }
  _publish(tx, events, affected);
  return change;
}

facts_change change_facts(catalog_store &store, edit_events &events,
                          std::span<const version_id> targets, const facts_patch &patch)
{
  catalog_write tx(store);
  return _change(tx, events, targets, patch);
}

std::vector<catalog_tag> suggest_tags(catalog_store &store, std::string_view match)
{
  statement rows(store, "SELECT id,name FROM tags WHERE instr(lower(name),lower(?))"
                        " ORDER BY name COLLATE NOCASE,name LIMIT 8", match);
  std::vector<catalog_tag> suggestions;
  while(rows.step()) suggestions.push_back({rows.integer(0), rows.text(1)});
  return suggestions;
}

facts_change attach_tag(catalog_store &store, edit_events &events, std::span<const version_id> targets,
                        std::string_view name, const std::optional<catalog_tag> &parent)
{
  if(name.empty() || name.find('\0') != name.npos || (parent && name.find('|') != name.npos))
    throw std::invalid_argument("invalid tag name");
  catalog_write tx(store);
  // a new tag can have the same spelling as the parent removed while the prompt was open
  if(parent && !statement(tx, "SELECT 1 FROM tags WHERE id=? AND name=?", parent->id, parent->name).step())
    throw std::invalid_argument("parent tag changed");
  std::string path = parent ? parent->name + "|" : "";
  path += name;
  return _change(tx, events, targets, {.tags={{path, true}}});
}

bool undo_facts(catalog_store &store, edit_events &events, const facts_change &change)
{
  catalog_write tx(store);
  std::set<version_id> affected;
  for(const auto &[id, values] : change.versions)
  {
    if(_read(tx, id) != values.after) return false;
    _write(tx, id, values.after, values.before);
    affected.insert(id);
  }
  for(const auto &[source, fields] : change.sources)
  {
    if(_source(tx, source) != fields.after) return false;
    _write_source(tx, source, fields.before, affected);
  }
  _publish(tx, events, affected);
  return true;
}
}
