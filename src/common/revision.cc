/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/revision.h"
#include "common/catalog_schema/sql.h"
#include "common/edit_codec.h"

#include <algorithm>
#include <utility>

namespace dt
{
// the ownership tables record the authored closure, including dependencies
// of disabled operations and stages outside a nested render's requested prefix
static revision_id _insert(catalog_write &tx, const revision_closure &document)
{
  const auto &resources = document.resources;
  for(const auto &[id, image] : resources.revisions)
    if(!statement(tx, "SELECT 1 FROM revisions WHERE id=? AND source=? AND edit=?",
                  id.value, image->source.bytes, encode_edit(*image)).step())
      throw std::invalid_argument("missing or replaced referenced revision");

  const auto bytes = encode_edit(*document.root);
  std::vector<asset_id> missing;
  for(const auto &[id, asset] : resources.assets)
  {
    statement existing(tx, "SELECT payload FROM assets WHERE id=?", id.bytes);
    if(!existing.step()) missing.push_back(id);
    else if(!std::ranges::equal(existing.blob(0), asset.bytes()))
      throw catalog_error(SQLITE_CORRUPT, "asset content does not match its identity");
  }

  revision_id revision;
  {
    statement add(tx, "INSERT INTO revisions(source,edit) VALUES(?,?) RETURNING id",
                  document.root->source.bytes, bytes);
    add.step();
    revision = revision_id{add.integer(0)};
  }
  for(const auto &[id, image] : resources.revisions)
    statement(tx, "INSERT INTO revision_refs(revision,target) VALUES(?,?)", revision.value, id.value).run();
  for(auto id : missing)
    statement(tx, "INSERT INTO assets(id,payload) VALUES(?,?)",
              id.bytes, resources.assets.at(id).bytes()).run();
  for(const auto &[id, asset] : resources.assets)
    statement(tx, "INSERT INTO revision_assets(revision,asset) VALUES(?,?)", revision.value, id.bytes).run();
  return revision;
}

revision_id insert_revision(catalog_write &tx, std::shared_ptr<const edit> root,
                            const revision_resources &available)
{
  return _insert(tx, resolve_authored(std::move(root), available));
}

static std::optional<revision_id> _save(catalog_write &tx, const version_info &expected,
                                        const revision_closure &document)
{
  if(document.root->source != expected.source)
    throw std::invalid_argument("edit belongs to another original");

  // BEGIN IMMEDIATE holds the writer slot through the head update. checking
  // first also leaves no orphan revision on conflict in a larger transaction.
  {
    statement current(tx, "SELECT head FROM versions WHERE id=? AND source=? AND removed=0",
                      expected.id.value, expected.source.bytes);
    if(!current.step()) return {};
    std::optional<revision_id> head;
    if(!current.is_null(0)) head = revision_id{current.integer(0)};
    if(head != expected.head) return {};
  }
  const auto id = _insert(tx, document);
  statement(tx, "UPDATE versions SET head=? WHERE id=?", id.value, expected.id.value).run();
  return id;
}

std::optional<revision_id> save_revision(catalog_write &tx, const version_info &expected,
                                         std::shared_ptr<const edit> root,
                                         const revision_resources &available)
{
  return _save(tx, expected, resolve_authored(std::move(root), available));
}

std::optional<revision_id> save_revision(catalog_store &store, edit_events &events,
                                         const version_info &expected, std::shared_ptr<const edit> root,
                                         const revision_resources &available)
{
  const auto document = resolve_authored(std::move(root), available);
  catalog_write tx(store);
  const auto id = _save(tx, expected, document);
  if(!id) return {};
  tx.commit();
  events.publish(saved_edit{expected.id, *id});
  return id;
}

revision_closure load_revision(catalog_store &store, revision_id id)
{
  std::shared_ptr<const edit> root;
  revision_resources available;
  {
    // hold a single SQLite read snapshot until every owned value has been
    // copied. release it before touching any external original.
    const auto read = [&](const statement &row) {
      auto image = std::make_shared<const edit>(decode_edit(row.blob(1)));
      if(!std::ranges::equal(image->source.bytes, row.blob(0)))
        throw catalog_error(SQLITE_CORRUPT, "inconsistent revision source");
      available.originals.try_emplace(image->source);
      return image;
    };
    statement head(store, "SELECT source,edit FROM revisions WHERE id=?", id.value);
    if(!head.step()) throw std::invalid_argument("missing revision");
    root = read(head);
    statement rows(store, "SELECT r.source,r.edit,r.id FROM revision_refs ref"
                          " JOIN revisions r ON r.id=ref.target WHERE ref.revision=?", id.value);
    while(rows.step()) available.revisions.emplace(revision_id{rows.integer(2)}, read(rows));

    statement payloads(store, "SELECT a.id,a.payload FROM revision_assets r"
                              " JOIN assets a ON a.id=r.asset WHERE r.revision=?", id.value);
    while(payloads.step())
    {
      pinned_asset asset(payloads.blob(1));
      if(!std::ranges::equal(asset.id().bytes, payloads.blob(0)))
        throw catalog_error(SQLITE_CORRUPT, "damaged revision asset");
      available.assets.emplace(asset.id(), std::move(asset));
    }
  }

  for(auto &[source, original] : available.originals)
  {
    auto binding = resolve_source(store, source);
    if(auto *resolved = std::get_if<resolved_source>(&binding)) original = std::move(resolved->source);
  }
  return resolve_authored(std::move(root), available);
}
}
