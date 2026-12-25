/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "catalog/catalog_schema/sql.h"
#include "ir/edit_codec.h"
#include "ir/edit_order.h"

#include <algorithm>
#include <limits>

namespace dt
{
static std::int64_t
_store (catalog_write &tx, std::string_view name,
        std::span<const std::uint8_t> bytes, std::string_view operation)
{
  if (name.empty () || name.find ('\0') != name.npos)
    throw std::invalid_argument ("invalid style name");
  statement add (
      tx, "INSERT INTO styles(name,edit,operation) VALUES(?,?,?) RETURNING id",
      name, bytes, operation);
  add.step ();
  return add.integer (0);
}

// field order matters when the black and white points would cross
static constexpr std::array _fields{ exposure_field::ev,
                                     exposure_field::black,
                                     exposure_field::compensate_bias,
                                     exposure_field::compensate_highlights,
                                     exposure_field::deflicker,
                                     exposure_field::percentile,
                                     exposure_field::target };

void
save_preset (catalog_store &store, std::string_view name,
             const exposure_preset &preset)
{
  if (preset.fields.empty () || preset.fields.size () > _fields.size ())
    throw std::invalid_argument ("invalid field selection");
  edit value{};
  value.stack.push_back ({ instance_id{ 1 }, preset.params });
  auto bytes = encode_edit (value);
  std::set<exposure_field> seen;
  for (auto field : preset.fields)
    {
      const auto code = std::ranges::find (_fields, field);
      if (code == _fields.end () || !seen.insert (field).second)
        throw std::invalid_argument ("invalid exposure field");
      bytes.push_back (code - _fields.begin ());
    }
  bytes.push_back (preset.fields.size ());
  catalog_write tx (store);
  _store (tx, name, bytes, "exposure");
  tx.commit ();
}

exposure_preset
load_preset (catalog_store &store, std::string_view name)
{
  statement row (
      store, "SELECT edit FROM styles WHERE name=? AND operation='exposure'",
      name);
  if (!row.step ())
    throw std::invalid_argument ("missing preset");
  const auto bytes = row.blob (0);
  if (bytes.empty () || bytes.back () == 0 || bytes.back () > _fields.size ()
      || bytes.back () >= bytes.size ())
    throw std::invalid_argument ("invalid preset");
  const auto body = bytes.first (bytes.size () - 1 - bytes.back ());
  const auto value = decode_edit (body);
  if (value.stack.size () != 1
      || !std::holds_alternative<exposure> (value.stack.front ().params))
    throw std::invalid_argument ("unsupported preset");
  exposure_preset preset{ std::get<exposure> (value.stack.front ().params),
                          {} };
  for (auto code : bytes.subspan (body.size (), bytes.back ()))
    {
      if (code >= _fields.size ()
          || std::ranges::find (preset.fields, _fields[code])
                 != preset.fields.end ())
        throw std::invalid_argument ("invalid exposure field");
      preset.fields.push_back (_fields[code]);
    }
  return preset;
}

bool
apply_preset (edit &image, instance_id target, const exposure_preset &preset,
              exposure_facts facts)
{
  const auto item = std::ranges::find (image.stack, target, &instance::id);
  if (item == image.stack.end ())
    return false;
  auto *params = std::get_if<exposure> (&item->params);
  if (!params)
    return false;
  auto next = *params;
  for (auto field : preset.fields)
    {
      auto changed = change_exposure (
          next, field, exposure_value (preset.params, field), facts);
      if (!changed)
        return false;
      next = *changed;
    }
  *params = next;
  return true;
}

void
save_style (catalog_store &store, std::string_view name, const edit &fragment,
            const revision_resources &resources)
{
  if (fragment.stack.empty ())
    throw std::invalid_argument ("empty style");
  edit detached{};
  detached.stack = fragment.stack;
  detached.masks = fragment.masks;
  auto bytes = encode_edit (detached);
  auto available = resources;
  available.originals.try_emplace (detached.source);
  const auto style = resolve_authored (
      std::make_shared<const edit> (std::move (detached)), available);
  catalog_write tx (store);
  const auto key = _store (tx, name, bytes, {});
  store_resources (tx, style.resources);
  for (const auto &[id, asset] : style.resources.assets)
    statement (tx, "INSERT INTO style_assets(style,asset) VALUES(?,?)", key,
               id.bytes)
        .run ();
  for (const auto &[id, nested] : style.resources.revisions)
    statement (tx, "INSERT INTO style_refs(style,target) VALUES(?,?)", key,
               id.value)
        .run ();
  tx.commit ();
}

edit_style
load_style (catalog_store &store, std::string_view name)
{
  statement row (
      store, "SELECT id,edit FROM styles WHERE name=? AND operation=''", name);
  if (!row.step ())
    throw std::invalid_argument ("missing style");
  edit_style result{ decode_edit (row.blob (1)),
                     load_style_resources (store, row.integer (0)) };
  return result;
}

bool
remove_style (catalog_store &store, std::string_view name)
{
  catalog_write tx (store);
  const bool found
      = statement (tx, "DELETE FROM styles WHERE name=? AND operation=''",
                   name)
            .run ()
        != 0;
  tx.commit ();
  return found;
}

std::vector<std::string>
style_names (catalog_store &store, bool presets)
{
  statement rows (store,
                  "SELECT name FROM styles WHERE operation=? ORDER BY name",
                  presets ? "exposure" : "");
  std::vector<std::string> names;
  while (rows.step ())
    names.push_back (rows.text (0));
  return names;
}

std::vector<version_info>
freeze_style_targets (catalog_store &store, const browse_targets &targets)
{
  std::vector<version_info> result;
  for (const auto id : targets.versions)
    {
      const auto version = find_version (store, id);
      if (!version)
        throw std::invalid_argument ("missing style target");
      result.push_back (*version);
    }
  return result;
}

void
append_style (edit &image, const edit &fragment)
{
  std::int64_t last = 0;
  for (const auto &item : image.stack)
    last = std::max (last, item.id.value);
  const auto mask
      = image.masks.empty () ? 0 : image.masks.rbegin ()->first.value;
  if (last == std::numeric_limits<std::int64_t>::max ()
      || mask == std::numeric_limits<std::int64_t>::max ()
      || append_instances (image, fragment, instance_id{ last + 1 },
                           mask_id{ mask + 1 })
             != order_error::none)
    throw std::invalid_argument ("incompatible style");
}

std::optional<style_change>
apply_style (catalog_store &store, edit_events &events,
             std::span<const version_info> targets, const edit_style &style)
{
  if (style.fragment.stack.empty ())
    throw std::invalid_argument ("empty style");
  catalog_write tx (store);
  style_change change;
  catalog_change notice;
  for (const auto &target : targets)
    {
      edit image{};
      revision_resources available = style.resources;
      if (target.head)
        {
          auto loaded = load_owned_revision (store, *target.head);
          image = *loaded.root;
          available.revisions.merge (loaded.resources.revisions);
          available.assets.merge (loaded.resources.assets);
          available.originals.merge (loaded.resources.originals);
        }
      image.source = target.source;
      available.originals.try_emplace (target.source);
      append_style (image, style.fragment);
      auto head = save_revision (
          tx, target, std::make_shared<const edit> (std::move (image)),
          available);
      if (!head)
        return {};
      change.updates.push_back ({ target, *head });
      notice.versions.push_back (target.id);
    }
  tx.commit ();
  if (!notice.versions.empty ())
    events.publish (std::move (notice));
  return change;
}

bool
undo_style (catalog_store &store, edit_events &events,
            const style_change &change)
{
  catalog_write tx (store);
  catalog_change notice;
  for (const auto &[before, after] : change.updates)
    {
      // revision identities are positive. a version without a previous save
      // returns to a null head
      if (!statement (tx,
                      "UPDATE versions SET head=nullif(?,0) WHERE id=? AND "
                      "source=? AND head=? AND removed=0",
                      before.head.value_or (revision_id{}).value,
                      before.id.value, before.source.bytes, after.value)
               .run ())
        return false;
      notice.versions.push_back (before.id);
    }
  tx.commit ();
  if (!notice.versions.empty ())
    events.publish (std::move (notice));
  return true;
}
}
