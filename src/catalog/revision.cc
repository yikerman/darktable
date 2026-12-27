/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/revision.h"
#include "catalog/catalog_schema/sql.h"
#include "ir/edit_codec.h"

#include <algorithm>
#include <ranges>
#include <set>
#include <utility>

namespace dt
{
// the ownership tables record the authored closure, including dependencies
// of disabled operations and stages outside a nested render's requested prefix
void
store_resources (catalog_write &tx, const revision_resources &resources)
{
  // the stored bytes can predate the current encoding, so compare both edits
  // in it
  for (const auto &[id, image] : resources.revisions)
    {
      statement stored (tx,
                        "SELECT edit FROM revisions WHERE id=? AND source=?",
                        id.value, image->source.bytes);
      if (!stored.step ()
          || encode_edit (decode_edit (stored.blob (0)))
                 != encode_edit (image))
        throw std::invalid_argument (
            "missing or replaced referenced revision");
    }

  for (const auto &[id, asset] : resources.assets)
    {
      statement existing (tx, "SELECT payload FROM assets WHERE id=?",
                          id.bytes);
      if (!existing.step ())
        statement (tx, "INSERT INTO assets(id,payload) VALUES(?,?)", id.bytes,
                   asset.bytes ())
            .run ();
      else if (!std::ranges::equal (existing.blob (0), asset.bytes ()))
        throw catalog_error (SQLITE_CORRUPT,
                             "asset content does not match its identity");
    }
}

static revision_id
_insert (catalog_write &tx, const revision_closure &document)
{
  const auto &resources = document.resources;
  const auto bytes = encode_edit (document.root);
  store_resources (tx, resources);
  revision_id revision;
  {
    statement add (
        tx, "INSERT INTO revisions(source,edit) VALUES(?,?) RETURNING id",
        document.root->source.bytes, bytes);
    add.step ();
    revision = revision_id{ add.integer (0) };
  }
  for (const auto &[id, image] : resources.revisions)
    statement (tx, "INSERT INTO revision_refs(revision,target) VALUES(?,?)",
               revision.value, id.value)
        .run ();
  for (const auto &[id, asset] : resources.assets)
    statement (tx, "INSERT INTO revision_assets(revision,asset) VALUES(?,?)",
               revision.value, id.bytes)
        .run ();
  return revision;
}

revision_id
insert_revision (catalog_write &tx, const valid_edit &root,
                 const revision_resources &available)
{
  return _insert (tx, resolve_authored (root, available));
}

// 568e41788a src/common/history.c:1910 compares enabled settings and masks,
// independently of instance names and bypassed parameters
static bool
_same_development (const edit &a, const edit &b)
{
  // a disabled stage can still locate a mask input or a layer source
  std::set<instance_id> anchors;
  for (const auto &[id, part] : a.masks)
    anchors.insert (part.producer);
  for (const auto &item : a.stack)
    if (const auto *layer = layer_of (item.params);
        layer && !layer->revision && layer->through && item.enabled)
      anchors.insert (*layer->through);

  const auto active = std::views::filter (
      [&] (const instance &item)
        { return item.enabled || anchors.contains (item.id); });
  return a.source == b.source && a.input == b.input && a.color == b.color
         && a.working == b.working && a.output == b.output
         && a.output_profile == b.output_profile && a.masks == b.masks
         && std::ranges::equal (
             a.stack | active, b.stack | active,
             [&] (const instance &x, const instance &y)
               {
                 return (x.id == y.id
                         || (!anchors.contains (x.id)
                             && !anchors.contains (y.id)))
                        && x.enabled == y.enabled && x.params == y.params
                        && x.coverage == y.coverage && x.opacity == y.opacity
                        && x.mode == y.mode && x.blend_ev == y.blend_ev
                        && x.blend_enabled == y.blend_enabled;
               });
}

static bool
_matches_initial (std::span<const std::uint8_t> bytes, const edit &current)
{
  try
    {
      return _same_development (*decode_edit (bytes), current);
    }
  catch (const std::invalid_argument &)
    {
      // an unavailable initial operation cannot prevent saving a valid head
      return false;
    }
}

static std::optional<revision_id>
_save (catalog_write &tx, const version_info &expected,
       const revision_closure &document)
{
  if (document.root->source != expected.source)
    throw std::invalid_argument ("edit belongs to another original");

  // BEGIN IMMEDIATE holds the writer slot through the head update. checking
  // first also leaves no orphan revision on conflict in a larger transaction.
  {
    statement current (
        tx, "SELECT head FROM versions WHERE id=? AND source=? AND removed=0",
        expected.id.value, expected.source.bytes);
    if (!current.step ())
      return {};
    std::optional<revision_id> head;
    if (!current.is_null (0))
      head = revision_id{ current.integer (0) };
    if (head != expected.head)
      return {};
  }
  const auto id = _insert (tx, document);
  // an undo can restore the initial development under a new head. compare
  // upgraded values here so a collection never has to decode the catalog
  statement start (tx,
                   "SELECT v.initial,r.edit FROM versions v JOIN revisions r "
                   "ON r.id=v.initial WHERE v.id=?",
                   expected.id.value);
  if (start.step () && _matches_initial (start.blob (1), *document.root))
    statement (tx,
               "INSERT INTO recipe_origins(revision,initial,automatic) "
               "VALUES(?1,?2,EXISTS(SELECT 1 FROM recipe_origins WHERE "
               "revision=?2 AND initial=?2 AND automatic))",
               id.value, start.integer (0))
        .run ();
  statement (tx, "UPDATE versions SET head=? WHERE id=?", id.value,
             expected.id.value)
      .run ();
  return id;
}

std::optional<revision_id>
save_revision (catalog_write &tx, const version_info &expected,
               const valid_edit &root, const revision_resources &available)
{
  return _save (tx, expected, resolve_authored (root, available));
}

std::optional<revision_id>
save_revision (catalog_store &store, edit_events &events,
               const version_info &expected, const valid_edit &root,
               const revision_resources &available)
{
  const auto document = resolve_authored (root, available);
  catalog_write tx (store);
  const auto id = _save (tx, expected, document);
  if (!id)
    return {};
  tx.commit ();
  events.publish (saved_edit{ expected.id, *id });
  return id;
}

static valid_edit
_read (const statement &row)
{
  const auto image = decode_edit (row.blob (1));
  if (!std::ranges::equal (image->source.bytes, row.blob (0)))
    throw catalog_error (SQLITE_CORRUPT, "inconsistent revision source");
  return image;
}

// both indexes contain transitive references. read each document and asset
// once.
static revision_resources
_resources (catalog_store &store, std::int64_t key, bool style)
{
  revision_resources result;
  statement rows (
      store,
      style ? "SELECT r.source,r.edit,r.id FROM style_refs s"
              " JOIN revisions r ON r.id=s.target WHERE s.style=?"
            : "SELECT r.source,r.edit,r.id FROM revision_refs ref"
              " JOIN revisions r ON r.id=ref.target WHERE ref.revision=?",
      key);
  while (rows.step ())
    {
      auto image = _read (rows);
      result.originals.try_emplace (image->source);
      result.revisions.emplace (revision_id{ rows.integer (2) },
                                std::move (image));
    }
  statement payloads (
      store,
      style ? "SELECT a.id,a.payload FROM style_assets s"
              " JOIN assets a ON a.id=s.asset WHERE s.style=?"
            : "SELECT a.id,a.payload FROM revision_assets r"
              " JOIN assets a ON a.id=r.asset WHERE r.revision=?",
      key);
  while (payloads.step ())
    {
      pinned_asset asset (payloads.blob (1));
      if (!std::ranges::equal (asset.id ().bytes, payloads.blob (0)))
        throw catalog_error (SQLITE_CORRUPT, "damaged owned asset");
      result.assets.emplace (asset.id (), std::move (asset));
    }
  return result;
}

revision_resources
load_style_resources (catalog_store &store, std::int64_t style)
{
  return _resources (store, style, true);
}

revision_closure
load_owned_revision (catalog_store &store, revision_id id)
{
  // keep the head statement open to read the complete closure at one snapshot
  statement head (store, "SELECT source,edit FROM revisions WHERE id=?",
                  id.value);
  if (!head.step ())
    throw std::invalid_argument ("missing revision");
  auto root = _read (head);
  auto available = _resources (store, id.value, false);
  available.originals.try_emplace (root->source);
  return resolve_authored (root, available);
}

revision_closure
load_revision (catalog_store &store, revision_id id)
{
  original_bindings originals;
  return load_revision (store, id, originals);
}

revision_closure
load_revision (catalog_store &store, revision_id id,
               original_bindings &originals)
{
  auto document = load_owned_revision (store, id);
  for (auto &[source, original] : document.resources.originals)
    {
      auto [it, first] = originals.try_emplace (source);
      if (first)
        {
          auto binding = resolve_source (store, source);
          if (auto *resolved = std::get_if<resolved_source> (&binding))
            it->second = std::move (resolved->source);
        }
      original = it->second;
    }
  return document;
}
}
