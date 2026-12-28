/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"

#include <algorithm>
#include <utility>

namespace dt
{
static metadata_fields
_metadata (statement &&rows)
{
  metadata_fields result;
  while (rows.step ())
    result.emplace (rows.text (0), rows.text (1));
  return result;
}

static metadata_fields
_read (auto &db, source_id id)
{
  return _metadata (statement (
      db, "SELECT key,value FROM source_metadata WHERE source=?", id.bytes));
}

static version_facts
_read (auto &db, version_id id)
{
  statement info (db, "SELECT rating,rejected FROM versions WHERE id=?",
                  id.value);
  if (!info.step ())
    throw std::invalid_argument ("version is unavailable");
  version_facts facts;
  facts.rating = info.integer (0);
  facts.rejected = info.integer (1);
  statement labels (db, "SELECT label FROM version_labels WHERE version=?",
                    id.value);
  while (labels.step ())
    facts.labels.insert (labels.integer (0));
  statement tags (
      db, "SELECT name FROM tags JOIN version_tags ON tag=id WHERE version=?",
      id.value);
  while (tags.step ())
    facts.tags.insert (tags.text (0));
  facts.metadata = _metadata (statement (
      db, "SELECT key,value FROM version_metadata WHERE version=?", id.value));
  return facts;
}

static std::optional<version_place>
_place (auto &db, version_id id)
{
  statement row (db,
                 "SELECT g.id,g.leader,v.position FROM versions v JOIN "
                 "photo_groups g ON g.id=v.photo_group"
                 " WHERE v.id=?",
                 id.value);
  if (!row.step ())
    return {};
  version_place place{ row.integer (0), { row.integer (1) }, {} };
  if (!row.is_null (2))
    place.position = row.text (2);
  return place;
}

static std::optional<tag_definition>
_tag (auto &db, std::int64_t id)
{
  statement row (db, "SELECT name,category,private FROM tags WHERE id=?", id);
  if (!row.step ())
    return {};
  tag_definition tag{
    row.text (0), row.integer (1) != 0, row.integer (2) != 0, {}
  };
  statement synonyms (db, "SELECT name FROM tag_synonyms WHERE tag=?", id);
  while (synonyms.step ())
    tag.synonyms.insert (synonyms.text (0));
  return tag;
}

static void
_require (auto &db, version_id id)
{
  if (!statement (db, "SELECT 1 FROM versions WHERE id=? AND removed=0",
                  id.value)
           .step ())
    throw std::invalid_argument ("version is unavailable");
}

version_facts
read_facts (catalog_store &store, version_id id)
{
  _require (store, id);
  return _read (store, id);
}

metadata_fields
read_metadata (catalog_store &store, source_id id)
{
  return _read (store, id);
}

metadata_fields
effective_metadata (catalog_store &store, version_id id)
{
  return _metadata (
      statement (store, "SELECT key,value FROM photo_metadata WHERE version=?",
                 id.value));
}

std::optional<version_place>
read_place (catalog_store &store, version_id id)
{
  return _place (store, id);
}

facts_patch
as_patch (const version_facts &facts)
{
  facts_patch patch{ .rating = facts.rating, .rejected = facts.rejected };
  for (int label : facts.labels)
    patch.labels.emplace (label, true);
  for (const auto &tag : facts.tags)
    patch.tags.emplace (tag, true);
  patch.metadata.insert (facts.metadata.begin (), facts.metadata.end ());
  return patch;
}

bool
valid_tag_name (std::string_view name)
{
  return !name.empty () && !name.contains ('\0') && name.front () != '|'
         && name.back () != '|' && !name.contains ("||");
}

static void
_check_name (std::string_view name)
{
  if (!valid_tag_name (name))
    throw std::invalid_argument ("invalid tag name");
}

static std::optional<std::int64_t>
_find_tag (catalog_write &tx, std::string_view name)
{
  statement row (tx, "SELECT id FROM tags WHERE name=?", name);
  return row.step () ? std::optional (row.integer (0)) : std::nullopt;
}

static void
_write (catalog_write &tx, version_id id, const version_facts &before,
        const version_facts &after)
{
  if (before.rating != after.rating || before.rejected != after.rejected)
    statement (tx, "UPDATE versions SET rating=?,rejected=? WHERE id=?",
               after.rating, int (after.rejected), id.value)
        .run ();
  for (int label : before.labels)
    if (!after.labels.contains (label))
      statement (tx, "DELETE FROM version_labels WHERE version=? AND label=?",
                 id.value, label)
          .run ();
  for (int label : after.labels)
    if (!before.labels.contains (label))
      statement (tx, "INSERT INTO version_labels(version,label) VALUES(?,?)",
                 id.value, label)
          .run ();
  for (const auto &tag : before.tags)
    if (!after.tags.contains (tag))
      statement (tx,
                 "DELETE FROM version_tags WHERE version=? AND tag=(SELECT id "
                 "FROM tags WHERE name=?)",
                 id.value, tag)
          .run ();
  for (const auto &tag : after.tags)
    if (!before.tags.contains (tag))
      statement (tx,
                 "INSERT INTO version_tags(version,tag) VALUES(?,(SELECT id "
                 "FROM tags WHERE name=?))",
                 id.value, tag)
          .run ();
  if (before.metadata != after.metadata)
    {
      statement (tx, "DELETE FROM version_metadata WHERE version=?", id.value)
          .run ();
      for (const auto &[key, value] : after.metadata)
        statement (
            tx,
            "INSERT INTO version_metadata(version,key,value) VALUES(?,?,?)",
            id.value, key, value)
            .run ();
    }
}

void
catalog_detail::write_source (catalog_write &tx, source_id source,
                              const metadata_fields &fields)
{
  statement (tx, "DELETE FROM source_metadata WHERE source=?", source.bytes)
      .run ();
  for (const auto &[key, value] : fields)
    statement (tx,
               "INSERT INTO source_metadata(source,key,value) VALUES(?,?,?)",
               source.bytes, key, value)
        .run ();
}

static void
_write_synonyms (catalog_write &tx, std::int64_t id,
                 const std::set<std::string> &names)
{
  statement (tx, "DELETE FROM tag_synonyms WHERE tag=?", id).run ();
  for (const auto &name : names)
    statement (tx, "INSERT INTO tag_synonyms(tag,name) VALUES(?,?)", id, name)
        .run ();
}

void
catalog_detail::define (catalog_write &tx, const tag_definition &tag)
{
  _check_name (tag.name);
  statement (tx,
             "INSERT INTO tags(name,category,private) VALUES(?,?,?) ON "
             "CONFLICT(name) DO UPDATE"
             " SET category=excluded.category,private=excluded.private",
             tag.name, int (tag.category), int (tag.is_private))
      .run ();
  _write_synonyms (tx, *_find_tag (tx, tag.name), tag.synonyms);
}

// frees the name while several tags exchange theirs
static void
_unname (catalog_write &tx, std::int64_t tag)
{
  statement (tx, "UPDATE tags SET name=char(1)||id WHERE id=?", tag).run ();
}

static void
_patch (metadata_fields &fields, const metadata_patch &changes)
{
  for (const auto &[key, value] : changes)
    {
      if (key.empty ())
        throw std::invalid_argument ("missing metadata key");
      if (!value)
        {
          fields.erase (key);
          continue;
        }
      const auto known
          = std::ranges::find (camera_fields (), key, &camera_field::key);
      if (known == camera_fields ().end () || !known->number
          || value->empty ())
        {
          fields[key] = *value;
          continue;
        }
      const auto number = fact_number (*value);
      if (!number)
        throw std::invalid_argument (key + " is a number");
      fields[key] = fact_text (*number);
    }
}

static void
_membership (auto &items, const auto &changes)
{
  for (const auto &[key, enabled] : changes)
    if (enabled)
      items.insert (key);
    else
      items.erase (key);
}

void
catalog_detail::change_version (catalog_write &tx, version_id id,
                                const facts_patch &patch, facts_change &change)
{
  _require (tx, id);
  auto before = _read (tx, id);
  auto after = before;
  if (patch.rating)
    after.rating = *patch.rating;
  if (patch.rejected)
    after.rejected = *patch.rejected;
  _membership (after.labels, patch.labels);
  _membership (after.tags, patch.tags);
  _patch (after.metadata, patch.metadata);
  if (before == after)
    return;
  for (const auto &tag : after.tags)
    if (!_find_tag (tx, tag))
      {
        define (tx, { tag });
        change.tags.emplace (
            *_find_tag (tx, tag),
            facts_change::delta<std::optional<tag_definition>>{ {},
                                                                { { tag } } });
      }
  _write (tx, id, before, after);
  change.versions.emplace (id, facts_change::delta<version_facts>{
                                   std::move (before), std::move (after) });
}

void
catalog_detail::publish (catalog_write &tx, edit_events &events,
                         const facts_change &change)
{
  std::set<version_id> affected;
  for (const auto &[id, unused] : change.versions)
    affected.insert (id);
  for (const auto &[id, unused] : change.places)
    affected.insert (id);
  for (const auto &[source, unused] : change.sources)
    {
      statement rows (tx,
                      "SELECT id FROM versions WHERE source=? AND removed=0",
                      source.bytes);
      while (rows.step ())
        affected.insert (version_id{ rows.integer (0) });
    }
  for (const auto &[tag, unused] : change.tags)
    {
      statement rows (tx,
                      "SELECT id FROM versions JOIN version_tags ON "
                      "version=id WHERE tag=? AND removed=0",
                      tag);
      while (rows.step ())
        affected.insert (version_id{ rows.integer (0) });
    }
  tx.commit ();
  // a tag without photographs still changes the dictionary
  if (!change.empty ())
    events.publish (catalog_change{ { affected.begin (), affected.end () } });
}

facts_change
catalog_detail::observe (catalog_write &tx, record_scope &scope,
                         const std::function<void ()> &action)
{
  const auto snapshot = [] (const auto &ids, auto read)
    {
      std::map<std::decay_t<decltype (*ids.begin ())>,
               decltype (read (*ids.begin ()))>
          records;
      for (const auto &id : ids)
        records.emplace (id, read (id));
      return records;
    };
  const auto all = [&]
    {
      return std::tuple{ snapshot (scope.versions, [&] (version_id id)
                                     { return _read (tx, id); }),
                         snapshot (scope.sources, [&] (source_id id)
                                     { return _read (tx, id); }),
                         snapshot (scope.places, [&] (version_id id)
                                     { return _place (tx, id); }),
                         snapshot (scope.tags, [&] (std::int64_t id)
                                     { return _tag (tx, id); }) };
    };
  auto before = all ();
  action ();
  auto after = all ();

  facts_change change;
  const auto compare = [] (auto &result, auto &old, auto &now)
    {
      for (auto &[id, value] : now)
        if (auto &previous = old[id]; previous != value)
          result.emplace (
              id, typename std::decay_t<decltype (result)>::mapped_type{
                      std::move (previous), std::move (value) });
    };
  compare (change.versions, std::get<0> (before), std::get<0> (after));
  compare (change.sources, std::get<1> (before), std::get<1> (after));
  compare (change.places, std::get<2> (before), std::get<2> (after));
  compare (change.tags, std::get<3> (before), std::get<3> (after));
  return change;
}

facts_change
change_facts (catalog_store &store, edit_events &events,
              std::span<const version_id> targets, const facts_patch &patch)
{
  catalog_write tx (store);
  facts_change change;
  for (auto id : std::set<version_id> (targets.begin (), targets.end ()))
    catalog_detail::change_version (tx, id, patch, change);
  catalog_detail::publish (tx, events, change);
  return change;
}

facts_change
inverse (facts_change change)
{
  const auto swap = [] (auto &records)
    {
      for (auto &[id, delta] : records)
        std::swap (delta.before, delta.after);
    };
  swap (change.versions);
  swap (change.sources);
  swap (change.places);
  swap (change.tags);
  return change;
}

static bool
_holds (catalog_write &tx, const facts_change &change, auto side)
{
  const auto same = [&] (const auto &records, auto read)
    {
      return std::ranges::all_of (
          records, [&] (const auto &item)
            { return read (item.first) == side (item.second); });
    };
  return same (change.tags, [&] (std::int64_t id) { return _tag (tx, id); })
         && same (change.places,
                  [&] (version_id id) { return _place (tx, id); })
         && same (change.sources,
                  [&] (source_id id) { return _read (tx, id); })
         && same (change.versions,
                  [&] (version_id id) { return _read (tx, id); });
}

// drops the tags that have to stay from the change
static void
_restore (catalog_write &tx, facts_change &change)
{
  // facts name their tags, so definitions come first and deletions last
  for (const auto &[id, unused] : change.tags)
    _unname (tx, id);
  for (const auto &[id, tag] : change.tags)
    if (tag.before)
      {
        statement (tx,
                   "INSERT INTO tags(id,name,category,private) "
                   "VALUES(?,?,?,?) ON CONFLICT(id) DO UPDATE"
                   " SET "
                   "name=excluded.name,category=excluded.category,private="
                   "excluded.private",
                   id, tag.before->name, int (tag.before->category),
                   int (tag.before->is_private))
            .run ();
        _write_synonyms (tx, id, tag.before->synonyms);
      }

  for (const auto &[id, place] : change.places)
    if (const auto &p = place.before)
      {
        statement (tx,
                   "INSERT INTO photo_groups(id,leader) VALUES(?,?) ON "
                   "CONFLICT DO NOTHING",
                   p->group, p->leader.value)
            .run ();
        statement (tx,
                   "UPDATE versions SET "
                   "removed=0,photo_group=?,position=nullif(?,'') WHERE id=?",
                   p->group, p->position.value_or (""), id.value)
            .run ();
      }
    else
      catalog_detail::remove (tx, id);
  // only a change that includes the leader can appoint it again
  for (const auto &[id, place] : change.places)
    if (const auto &p = place.before; p && p->leader == id)
      statement (tx, "UPDATE photo_groups SET leader=? WHERE id=?", id.value,
                 p->group)
          .run ();

  for (const auto &[id, fields] : change.sources)
    catalog_detail::write_source (tx, id, fields.before);
  for (const auto &[id, facts] : change.versions)
    _write (tx, id, _read (tx, id), facts.before);
  std::erase_if (
      change.tags,
      [&] (const auto &item)
        {
          const auto &[id, tag] = item;
          if (tag.before
              || statement (tx,
                            "DELETE FROM tags WHERE id=?1 AND NOT EXISTS"
                            " (SELECT 1 FROM version_tags WHERE tag=?1)",
                            id)
                     .run ())
            return false;
          statement (tx, "UPDATE tags SET name=? WHERE id=?", tag.after->name,
                     id)
              .run ();
          return true;
        });
}

bool
undo_facts (catalog_store &store, edit_events &events, facts_change change)
{
  try
    {
      catalog_write tx (store);
      if (!_holds (tx, change, [] (const auto &delta) -> const auto &
                     { return delta.after; }))
        return false;
      _restore (tx, change);
      if (!_holds (tx, change, [] (const auto &delta) -> const auto &
                     { return delta.before; }))
        return false;
      catalog_detail::publish (tx, events, change);
      return true;
    }
  catch (const catalog_error &error)
    {
      // a later write uses a name, a place or a tag that this would take back
      if ((error.code & 0xff) == SQLITE_CONSTRAINT)
        return false;
      throw;
    }
}

std::vector<catalog_tag>
suggest_tags (catalog_store &store, std::string_view match)
{
  statement rows (store,
                  "SELECT id,name FROM tags WHERE instr(lower(name),lower(?))"
                  " ORDER BY name COLLATE NOCASE,name LIMIT 8",
                  match);
  std::vector<catalog_tag> suggestions;
  while (rows.step ())
    suggestions.push_back ({ rows.integer (0), rows.text (1) });
  return suggestions;
}

std::vector<listed_tag>
list_tags (catalog_store &store)
{
  std::vector<listed_tag> tags;
  statement rows (store, R"(
    WITH usage AS (
      SELECT tag, count(*) AS n FROM version_tags JOIN versions ON id=version
      WHERE removed=0 GROUP BY tag)
    SELECT t.id,t.name,t.category,t.private,usage.n,s.name
    FROM tags t LEFT JOIN usage ON usage.tag=t.id
      LEFT JOIN tag_synonyms s ON s.tag=t.id ORDER BY t.name)");
  while (rows.step ())
    {
      if (tags.empty () || tags.back ().id != rows.integer (0))
        tags.push_back (
            { rows.integer (0),
              { rows.text (1), rows.integer (2) != 0, rows.integer (3) != 0 },
              rows.integer (4) });
      if (!rows.is_null (5))
        tags.back ().tag.synonyms.insert (rows.text (5));
    }
  return tags;
}

facts_change
attach_tag (catalog_store &store, edit_events &events,
            std::span<const version_id> targets, std::string_view name,
            const std::optional<catalog_tag> &parent)
{
  _check_name (name);
  if (parent && name.find ('|') != name.npos)
    throw std::invalid_argument ("invalid tag name");
  catalog_write tx (store);
  // a new tag can have the same spelling as the parent removed while the
  // prompt was open
  if (parent
      && !statement (tx, "SELECT 1 FROM tags WHERE id=? AND name=?",
                     parent->id, parent->name)
              .step ())
    throw std::invalid_argument ("parent tag changed");
  std::string path = parent ? parent->name + "|" : "";
  path += name;
  facts_change change;
  for (auto id : std::set<version_id> (targets.begin (), targets.end ()))
    catalog_detail::change_version (tx, id, { .tags = { { path, true } } },
                                    change);
  catalog_detail::publish (tx, events, change);
  return change;
}

static void
_attached (catalog_write &tx, std::int64_t tag, std::set<version_id> &versions)
{
  statement rows (tx, "SELECT version FROM version_tags WHERE tag=?", tag);
  while (rows.step ())
    versions.insert (version_id{ rows.integer (0) });
}

static void
_delete (catalog_write &tx, std::int64_t tag)
{
  statement (tx, "DELETE FROM version_tags WHERE tag=?", tag).run ();
  statement (tx, "DELETE FROM tags WHERE id=?", tag).run ();
}

facts_change
define_tags (catalog_store &store, edit_events &events,
             std::span<const tag_definition> tags)
{
  catalog_write tx (store);
  catalog_detail::record_scope scope;
  const auto collect = [&]
    {
      for (const auto &tag : tags)
        if (const auto id = _find_tag (tx, tag.name))
          scope.tags.insert (*id);
    };
  collect ();
  const auto change
      = catalog_detail::observe (tx, scope,
                                 [&]
                                   {
                                     for (const auto &tag : tags)
                                       catalog_detail::define (tx, tag);
                                     collect ();
                                   });
  catalog_detail::publish (tx, events, change);
  return change;
}

std::optional<facts_change>
move_tag (catalog_store &store, edit_events &events, std::string_view from,
          std::string_view to, bool merge)
{
  _check_name (to);
  catalog_write tx (store);
  std::map<std::int64_t, std::string> renamed;
  {
    statement rows (tx,
                    "SELECT id,?2||substr(name,length(?1)+1) FROM tags"
                    " WHERE name=?1 OR substr(name,1,length(?1)+1)=?1||'|'",
                    from, to);
    while (rows.step ())
      renamed.emplace (rows.integer (0), rows.text (1));
  }
  if (renamed.empty ())
    throw std::invalid_argument ("tag is unavailable");

  catalog_detail::record_scope scope;
  std::map<std::int64_t, std::int64_t> merged;
  for (const auto &[id, name] : renamed)
    {
      scope.tags.insert (id);
      const auto existing = _find_tag (tx, name);
      if (!existing || renamed.contains (*existing))
        continue;
      if (!merge)
        return {};
      merged.emplace (id, *existing);
      _attached (tx, id, scope.versions);
    }
  const auto change = catalog_detail::observe (
      tx, scope,
      [&]
        {
          for (const auto &[id, target] : merged)
            {
              statement (tx,
                         "INSERT OR IGNORE INTO version_tags(version,tag)"
                         " SELECT version,? FROM version_tags WHERE tag=?",
                         target, id)
                  .run ();
              _delete (tx, id);
            }
          for (const auto &[id, unused] : renamed)
            _unname (tx, id);
          for (const auto &[id, name] : renamed)
            statement (tx, "UPDATE tags SET name=? WHERE id=?", name, id)
                .run ();
        });
  catalog_detail::publish (tx, events, change);
  return change;
}

facts_change
delete_tags (catalog_store &store, edit_events &events,
             std::span<const std::string> names)
{
  catalog_write tx (store);
  catalog_detail::record_scope scope;
  for (const auto &name : names)
    {
      const auto id = _find_tag (tx, name);
      if (!id)
        throw std::invalid_argument ("tag is unavailable");
      scope.tags.insert (*id);
      _attached (tx, *id, scope.versions);
    }
  const auto change
      = catalog_detail::observe (tx, scope,
                                 [&]
                                   {
                                     for (const auto id : scope.tags)
                                       _delete (tx, id);
                                   });
  catalog_detail::publish (tx, events, change);
  return change;
}

void
save_setting (catalog_store &store, std::string_view kind,
              std::string_view name, const std::optional<std::string> &value)
{
  catalog_write tx (store);
  save_setting (tx, kind, name, value);
  tx.commit ();
}

void
save_setting (catalog_write &tx, std::string_view kind, std::string_view name,
              const std::optional<std::string> &value)
{
  if (kind.empty () || name.empty ())
    throw std::invalid_argument ("missing name");
  if (value)
    statement (tx,
               "INSERT INTO saved_settings(kind,name,value) VALUES(?,?,?)"
               " ON CONFLICT DO UPDATE SET value=excluded.value",
               kind, name, *value)
        .run ();
  else
    statement (tx, "DELETE FROM saved_settings WHERE kind=? AND name=?", kind,
               name)
        .run ();
}

std::map<std::string, std::string>
saved_settings (catalog_store &store, std::string_view kind)
{
  return _metadata (statement (
      store, "SELECT name,value FROM saved_settings WHERE kind=?", kind));
}
}
