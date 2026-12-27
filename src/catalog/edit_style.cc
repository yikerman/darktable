/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "catalog/catalog_schema/sql.h"

#include <algorithm>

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

void
save_preset (catalog_store &store, std::string_view name,
             const partial_settings &preset)
{
  const auto bytes = encode_settings (preset);
  catalog_write tx (store);
  _store (tx, name, bytes, preset.values.name);
  tx.commit ();
}

partial_settings
load_preset (catalog_store &store, std::string_view operation,
             std::string_view name)
{
  statement row (store, "SELECT edit FROM styles WHERE operation=? AND name=?",
                 operation, name);
  if (!row.step ())
    throw std::invalid_argument ("missing preset");
  return decode_settings (row.blob (0));
}

static void
_keep_assets (catalog_write &tx, std::int64_t style,
              const std::map<asset_id, pinned_asset> &assets)
{
  for (const auto &[id, asset] : assets)
    statement (tx, "INSERT INTO style_assets(style,asset) VALUES(?,?)", style,
               id.bytes)
        .run ();
}

static void
_check_panel (std::string_view panel, const color_change &colors)
{
  const bool input = colors.input || colors.working;
  if (input == colors.output.has_value ()
      || panel != (input ? input_color_panel : output_color_panel))
    throw std::invalid_argument ("invalid color preset");
}

void
save_color_preset (catalog_store &store, std::string_view panel,
                   std::string_view name, const color_preset &preset)
{
  _check_panel (panel, preset.colors);
  const auto &[input, working, output] = preset.colors;
  revision_resources used;
  for (const auto &id : { input ? input->icc : std::nullopt,
                          output ? output->profile : std::nullopt })
    if (id)
      {
        auto asset = preset.profiles.find (*id);
        if (asset == preset.profiles.end () || asset->second.id () != *id)
          throw std::invalid_argument ("missing color profile");
        used.assets.insert (*asset);
      }
  catalog_write tx (store);
  const auto key = _store (tx, name, encode_colors (preset.colors), panel);
  store_resources (tx, used);
  _keep_assets (tx, key, used.assets);
  tx.commit ();
}

color_preset
load_color_preset (catalog_store &store, std::string_view panel,
                   std::string_view name)
{
  statement row (store,
                 "SELECT id,edit FROM styles WHERE operation=? AND name=?",
                 panel, name);
  if (!row.step ())
    throw std::invalid_argument ("missing preset");
  auto colors = decode_colors (row.blob (1));
  _check_panel (panel, colors);
  return { colors, load_style_resources (store, row.integer (0)).assets };
}

edit_change
apply_preset (edit image, instance_id target, const partial_settings &preset)
{
  const auto item = std::ranges::find (image.stack, target, &instance::id);
  if (item == image.stack.end () || item->params.name != preset.values.name)
    return std::unexpected (edit_error{
        edit_problem::missing_instance, target, {}, preset.values.name });
  operation_fields changes;
  for (const auto &key : preset.keys)
    changes.emplace (key, preset.values.fields.at (key));
  item->params.patch (changes);
  return validate_order (std::move (image));
}

void
save_style (catalog_store &store, std::string_view name,
            const valid_fragment &fragment,
            const revision_resources &resources)
{
  if (fragment->stack.empty ())
    throw std::invalid_argument ("empty style");
  const auto bytes = encode_fragment (fragment);
  const auto owned = resolve_fragment (fragment, resources);
  catalog_write tx (store);
  const auto key = _store (tx, name, bytes, {});
  store_resources (tx, owned);
  _keep_assets (tx, key, owned.assets);
  for (const auto &[id, nested] : owned.revisions)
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
  edit_style result{ decode_fragment (row.blob (1)),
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
preset_names (catalog_store &store, std::string_view operation)
{
  statement rows (store,
                  "SELECT name FROM styles WHERE operation=? ORDER BY name",
                  operation);
  std::vector<std::string> names;
  while (rows.step ())
    names.push_back (rows.text (0));
  return names;
}

std::vector<std::string>
style_names (catalog_store &store)
{
  return preset_names (store, "");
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

std::optional<style_change>
apply_style (catalog_store &store, edit_events &events,
             std::span<const version_info> targets, const edit_style &style)
{
  if (style.fragment->stack.empty ())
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
      const auto styled = append_fragment (std::move (image), style.fragment);
      if (!styled)
        {
          change.refused.push_back ({ target, styled.error () });
          continue;
        }
      const auto head = save_revision (tx, target, *styled, available);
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

static bool
_restore (catalog_store &store, edit_events &events,
          const style_change &change, bool forward)
{
  catalog_write tx (store);
  catalog_change notice;
  for (const auto &[before, after] : change.updates)
    {
      // revision identities are positive. a version without a previous save
      // returns to a null head
      const auto earlier = before.head.value_or (revision_id{}).value;
      if (!statement (tx,
                      "UPDATE versions SET head=nullif(?,0) WHERE id=? AND "
                      "source=? AND head IS nullif(?,0) AND removed=0",
                      forward ? after.value : earlier, before.id.value,
                      before.source.bytes, forward ? earlier : after.value)
               .run ())
        return false;
      notice.versions.push_back (before.id);
    }
  tx.commit ();
  if (!notice.versions.empty ())
    events.publish (std::move (notice));
  return true;
}

bool
undo_style (catalog_store &store, edit_events &events,
            const style_change &change)
{
  return _restore (store, events, change, false);
}

bool
redo_style (catalog_store &store, edit_events &events,
            const style_change &change)
{
  return _restore (store, events, change, true);
}
}
