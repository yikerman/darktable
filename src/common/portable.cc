/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/portable.h"
#include "common/catalog_schema/schema.h"
#include "common/catalog_schema/sql.h"

#include <algorithm>
#include <utility>

namespace dt
{
static bool _embed(catalog_write &tx, const pinned_source &original)
{
  const auto id = original.id().bytes;
  if(!statement(tx, "INSERT INTO assets(id,payload) VALUES(?,?) ON CONFLICT DO NOTHING",
                id, original.bytes()).run())
  {
    statement row(tx, "SELECT payload FROM assets WHERE id=?", id);
    if(!row.step() || !std::ranges::equal(row.blob(0), original.bytes()))
      throw catalog_error(SQLITE_CORRUPT, "damaged original payload");
  }
  return statement(tx, "INSERT INTO embedded_originals(source) VALUES(?) ON CONFLICT DO NOTHING", id).run();
}

// a render can stop at an earlier stage of B. copying B still requires all
// its later dependencies, so order whole revisions rather than render stages.
static revision_id _copy(catalog_write &tx, const revision_closure &document, bool embed,
                         catalog_change &change)
{
  const auto &available = document.resources;
  for(const auto &[source, bytes] : available.originals)
  {
    statement(tx, "INSERT INTO sources(id) VALUES(?) ON CONFLICT DO NOTHING", source.bytes).run();
    if(!embed) continue;
    if(!bytes) throw std::invalid_argument("missing original for embedded document");
    if(_embed(tx, *bytes))
    {
      statement siblings(tx, "SELECT id FROM versions WHERE source=? AND removed=0", source.bytes);
      while(siblings.step()) change.versions.push_back(version_id{siblings.integer(0)});
    }
  }

  std::map<revision_id, std::vector<revision_id>> users;
  std::map<revision_id, std::size_t> pending;
  std::vector<revision_id> ready;
  for(const auto &[id, image] : available.revisions)
  {
    auto &count = pending[id];
    for(const auto &item : image->stack)
      if(const auto *layer = std::get_if<overlay>(&item.params); layer && layer->revision)
      {
        users[*layer->revision].push_back(id);
        ++count;
      }
    if(count == 0) ready.push_back(id);
  }

  revision_resources local{{}, available.assets, available.originals};
  std::map<revision_id, revision_id> ids;
  const auto insert = [&](const edit &image) {
    auto copy = std::make_shared<edit>(image);
    for(auto &item : copy->stack)
      if(auto *layer = std::get_if<overlay>(&item.params); layer && layer->revision)
        layer->revision = ids.at(*layer->revision);
    const auto id = insert_revision(tx, copy, local);
    local.revisions.emplace(id, std::move(copy));
    return id;
  };
  while(!ready.empty())
  {
    const auto id = ready.back();
    ready.pop_back();
    ids.emplace(id, insert(*available.revisions.at(id)));
    for(auto user : users[id])
      if(--pending.at(user) == 0) ready.push_back(user);
  }
  if(ids.size() != available.revisions.size())
    throw std::invalid_argument("cyclic portable revisions");
  return insert(*document.root);
}

void export_portable(const std::filesystem::path &path, const revision_closure &document,
                     portable_originals originals)
{
  const auto authored = resolve_authored(document.root, document.resources);
  const bool embed = originals == portable_originals::embed;
  catalog_store package(std::filesystem::path{}); // private temporary SQLite database
  catalog_write tx(package);
  catalog_change change;
  const auto root = _copy(tx, authored, embed, change);
  statement(tx, portable_schema).run();
  statement(tx, "INSERT INTO portable_document(root,embedded) VALUES(?,?)", root.value, int(embed)).run();
  tx.commit();
  package.backup(path);
}

static revision_closure _read(const std::filesystem::path &path)
{
  auto package = catalog_store::read_only(path);
  statement manifest(package, "SELECT root,embedded FROM portable_document"
                              " WHERE (SELECT COUNT(*) FROM portable_document)=1"
                              " AND NOT EXISTS (SELECT 1 FROM locations)");
  if(!manifest.step() || statement(package, "PRAGMA foreign_key_check").step())
    throw std::invalid_argument("invalid portable document");
  auto document = load_revision(package, revision_id{manifest.integer(0)});
  for(const auto &[id, original] : document.resources.originals)
    if(original.has_value() != bool(manifest.integer(1)))
      throw std::invalid_argument("incomplete portable document");
  return document;
}

portable_import import_portable(catalog_store &store, edit_events &events, const std::filesystem::path &path)
{
  const auto document = _read(path);
  const auto &originals = document.resources.originals;
  const bool embed = originals.at(document.root->source).has_value();
  std::vector<source_id> missing;
  if(!embed)
    for(const auto &[id, bytes] : originals)
      if(std::holds_alternative<source_error>(resolve_source(store, id))) missing.push_back(id);

  catalog_change change;
  catalog_write tx(store);
  const auto head = _copy(tx, document, embed, change);
  version_id version;
  {
    statement row(tx, "INSERT INTO versions(source,head) VALUES(?,?) RETURNING id",
                  document.root->source.bytes, head.value);
    row.step();
    version = version_id{row.integer(0)};
  }
  change.versions.push_back(version);
  tx.commit();
  events.publish(std::move(change));
  return {version, head, std::move(missing)};
}
}
