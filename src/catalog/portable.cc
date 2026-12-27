/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/portable.h"
#include "catalog/catalog_schema/schema.h"
#include "catalog/catalog_schema/sql.h"

#include <algorithm>
#include <utility>

namespace dt
{
static bool
_embed (catalog_write &tx, const pinned_source &original)
{
  const auto id = original.id ().bytes;
  if (!statement (
           tx,
           "INSERT INTO assets(id,payload) VALUES(?,?) ON CONFLICT DO NOTHING",
           id, original.bytes ())
           .run ())
    {
      statement row (tx, "SELECT payload FROM assets WHERE id=?", id);
      if (!row.step ()
          || !std::ranges::equal (row.blob (0), original.bytes ()))
        throw catalog_error (SQLITE_CORRUPT, "damaged original payload");
    }
  return statement (tx,
                    "INSERT INTO embedded_originals(source) VALUES(?) ON "
                    "CONFLICT DO NOTHING",
                    id)
      .run ();
}

// a render can stop at an earlier stage of B. copying B still requires all
// its later dependencies, so order whole revisions rather than render stages.
std::map<revision_id, revision_id>
catalog_detail::copy_references (catalog_write &tx,
                                 revision_resources &available, bool embed,
                                 catalog_change &change)
{
  for (const auto &[source, bytes] : available.originals)
    {
      statement (tx,
                 "INSERT INTO sources(id) VALUES(?) ON CONFLICT DO NOTHING",
                 source.bytes)
          .run ();
      if (!embed)
        continue;
      if (!bytes)
        throw std::invalid_argument ("missing original for embedded document");
      if (_embed (tx, *bytes))
        {
          statement siblings (
              tx, "SELECT id FROM versions WHERE source=? AND removed=0",
              source.bytes);
          while (siblings.step ())
            change.versions.push_back (version_id{ siblings.integer (0) });
        }
    }

  std::map<revision_id, std::vector<revision_id>> users;
  std::map<revision_id, std::size_t> pending;
  std::vector<revision_id> ready;
  for (const auto &[id, image] : available.revisions)
    {
      auto &count = pending[id];
      for (const auto &item : image->stack)
        if (const auto *layer = layer_of (item.params);
            layer && layer->revision)
          {
            users[*layer->revision].push_back (id);
            ++count;
          }
      if (count == 0)
        ready.push_back (id);
    }

  revision_resources local{ {}, available.assets, available.originals };
  std::map<revision_id, revision_id> ids;
  const auto insert = [&] (edit image)
    {
      for (auto &item : image.stack)
        rebind_layer (item.params, ids);
      // a reference to another revision has no rule within the edit
      const auto copy = present (validate_order (std::move (image)));
      const auto id = insert_revision (tx, copy, local);
      local.revisions.emplace (id, copy);
      return id;
    };
  while (!ready.empty ())
    {
      const auto id = ready.back ();
      ready.pop_back ();
      ids.emplace (id, insert (*available.revisions.at (id)));
      for (auto user : users[id])
        if (--pending.at (user) == 0)
          ready.push_back (user);
    }
  if (ids.size () != available.revisions.size ())
    throw std::invalid_argument ("cyclic portable revisions");
  available.revisions = std::move (local.revisions);
  return ids;
}

void
catalog_detail::rebind_layer (operation_values &params,
                              const std::map<revision_id, revision_id> &ids)
{
  if (auto *layer = layer_of (params); layer && layer->revision)
    layer->revision = ids.at (*layer->revision);
}

static revision_id
_copy (catalog_write &tx, const revision_closure &document, bool embed,
       catalog_change &change)
{
  auto resources = document.resources;
  const auto ids
      = catalog_detail::copy_references (tx, resources, embed, change);
  edit root = *document.root;
  for (auto &item : root.stack)
    catalog_detail::rebind_layer (item.params, ids);
  return insert_revision (tx, checked (validate_order (std::move (root))),
                          resources);
}

struct description
{
  version_facts facts;
  metadata_fields source;
  std::vector<tag_definition> tags;
};

static description
_describe (catalog_store &store, version_id version, source_id source)
{
  description result{ read_facts (store, version),
                      read_metadata (store, source),
                      {} };
  for (auto &[id, tag, count] : list_tags (store))
    if (result.facts.tags.contains (tag.name))
      result.tags.push_back (std::move (tag));
  return result;
}

static version_id
_add_version (catalog_write &tx, source_id source, revision_id head,
              const std::optional<description> &described)
{
  version_id version;
  {
    statement row (
        tx, "INSERT INTO versions(source,head) VALUES(?,?) RETURNING id",
        source.bytes, head.value);
    row.step ();
    version = version_id{ row.integer (0) };
  }
  if (described)
    {
      for (const auto &tag : described->tags)
        if (!statement (tx, "SELECT 1 FROM tags WHERE name=?", tag.name)
                 .step ())
          catalog_detail::define (tx, tag);
      facts_change unused;
      catalog_detail::change_version (tx, version, as_patch (described->facts),
                                      unused);
      if (!statement (tx, "SELECT 1 FROM source_metadata WHERE source=?",
                      source.bytes)
               .step ())
        catalog_detail::write_source (tx, source, described->source);
    }
  return version;
}

static void
_export (const std::filesystem::path &path, const revision_closure &document,
         portable_originals originals,
         const std::optional<description> &described)
{
  const auto authored = resolve_authored (document.root, document.resources);
  const bool embed = originals == portable_originals::embed;
  catalog_store package (
      std::filesystem::path{}); // private temporary SQLite database
  catalog_write tx (package);
  catalog_change change;
  const auto root = _copy (tx, authored, embed, change);
  if (described)
    _add_version (tx, document.root->source, root, described);
  statement (tx, portable_schema).run ();
  statement (tx, "INSERT INTO portable_document(root,embedded) VALUES(?,?)",
             root.value, int (embed))
      .run ();
  tx.commit ();
  package.backup (path);
}

void
export_portable (const std::filesystem::path &path,
                 const revision_closure &document,
                 portable_originals originals)
{
  _export (path, document, originals, {});
}

void
export_portable (const std::filesystem::path &path, catalog_store &store,
                 version_id id, portable_originals originals)
{
  const auto version = find_version (store, id);
  if (!version)
    throw std::invalid_argument ("photograph without an edit");
  export_portable (path, store, *version, originals);
}

void
export_portable (const std::filesystem::path &path, catalog_store &store,
                 const version_info &version, portable_originals originals)
{
  if (!version.head)
    throw std::invalid_argument ("photograph without an edit");
  const auto document = load_revision (store, *version.head);
  if (document.root->source != version.source)
    throw std::invalid_argument ("edit belongs to another original");
  _export (path, document, originals,
           _describe (store, version.id, version.source));
}

struct portable_package
{
  revision_closure document;
  std::optional<description> described;
};

static portable_package
_read (const std::filesystem::path &path)
{
  auto package = catalog_store::snapshot (path);
  statement manifest (package,
                      "SELECT root,embedded FROM portable_document"
                      " WHERE (SELECT COUNT(*) FROM portable_document)=1"
                      " AND NOT EXISTS (SELECT 1 FROM locations)");
  if (!manifest.step ()
      || statement (package, "PRAGMA foreign_key_check").step ())
    throw std::invalid_argument ("invalid portable document");
  const auto root = revision_id{ manifest.integer (0) };
  portable_package result{ load_revision (package, root), {} };
  for (const auto &[id, original] : result.document.resources.originals)
    if (original.has_value () != bool (manifest.integer (1)))
      throw std::invalid_argument ("incomplete portable document");
  const auto source = result.document.root->source;
  if (const auto versions = source_versions (package, source);
      !versions.empty ())
    result.described = _describe (package, versions.front (), source);
  return result;
}

portable_import
import_portable (catalog_store &store, edit_events &events,
                 const std::filesystem::path &path)
{
  const auto [document, described] = _read (path);
  const auto &originals = document.resources.originals;
  const bool embed = originals.at (document.root->source).has_value ();
  std::vector<source_id> missing;
  if (!embed)
    for (const auto &[id, bytes] : originals)
      if (std::holds_alternative<source_error> (resolve_source (store, id)))
        missing.push_back (id);

  catalog_change change;
  catalog_write tx (store);
  const auto head = _copy (tx, document, embed, change);
  const auto version
      = _add_version (tx, document.root->source, head, described);
  change.versions.push_back (version);
  tx.commit ();
  events.publish (std::move (change));
  return { version, head, std::move (missing) };
}
}
