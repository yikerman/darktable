/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/edit_presets.h"

#include <algorithm>

namespace dt
{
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
  catalog_detail::store_recipe (tx, panel, name, encode_colors (preset.colors),
                                used, {});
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

void
save_style (catalog_store &store, std::string_view name,
            const valid_fragment &fragment,
            const revision_resources &resources, const recipe_options &options,
            std::string_view replace)
{
  if (fragment->stack.empty ())
    throw std::invalid_argument ("empty style");
  const auto bytes = encode_fragment (fragment);
  const auto owned = resolve_fragment (fragment, resources);
  catalog_write tx (store);
  catalog_detail::store_recipe (tx, {}, name, bytes, owned, options, replace);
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
remove_style (catalog_store &store, std::string_view name,
              std::string_view operation)
{
  catalog_write tx (store);
  const bool found
      = statement (tx, "DELETE FROM styles WHERE name=? AND operation=?", name,
                   operation)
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

static edit_style
_parts (edit_fragment parts, const revision_resources &resources,
        const std::optional<std::set<instance_id>> &selection)
{
  std::set<instance_id> excluded;
  std::erase_if (parts.stack,
                 [&] (const auto &item)
                   {
                     if (selection ? !selection->contains (item.id)
                                   : operation (item.params.name).unsafe_copy)
                       return excluded.insert (item.id).second;
                     return false;
                   });
  std::erase_if (parts.masks, [&] (const auto &part)
                   { return excluded.contains (part.second.producer); });
  if (parts.stack.empty ())
    throw std::invalid_argument ("no edits to copy");
  auto fragment = checked (validate_fragment (std::move (parts)));
  return { fragment, resolve_fragment (fragment, resources) };
}

edit_style
copy_parts (const valid_edit &root, const revision_resources &resources,
            const std::optional<std::set<instance_id>> &selection)
{
  return _parts (*checked (detach (root)), resources, selection);
}

edit_style
choose_parts (const edit_style &style, const std::set<instance_id> &selection)
{
  return _parts (*style.fragment, style.resources, selection);
}

edit_change
preview_style (const valid_edit &root, const valid_fragment &style,
               paste_mode mode)
{
  if (mode == paste_mode::append)
    return append_fragment (*root, style);
  edit fresh = *root;
  std::erase_if (fresh.stack,
                 [&] (const instance &item)
                   {
                     const auto &spec = operation (item.params.name);
                     return spec.formats (root->input.kind).reads
                                == picture::rgb
                            && !spec.unsafe_copy;
                   });
  std::erase_if (fresh.masks, [&] (const auto &part)
                   { return !find_instance (fresh, part.second.producer); });
  return overwrite_operations (std::move (fresh), root, style);
}

static std::optional<style_change>
_apply (catalog_store &store, catalog_write &tx,
        std::span<const version_info> targets, const edit_style &style,
        paste_mode mode)
{
  if (style.fragment->stack.empty ())
    throw std::invalid_argument ("empty style");
  style_change change;
  for (const auto &target : targets)
    {
      if (const auto current = find_version (store, target.id);
          !current || current->source != target.source
          || current->head != target.head)
        return {};
      revision_resources available = style.resources;
      available.originals.try_emplace (target.source);
      const auto root = [&]
        {
          if (!target.head)
            {
              edit image{};
              image.source = target.source;
              return checked (validate_order (std::move (image)));
            }
          auto loaded = load_owned_revision (store, *target.head);
          available.revisions.merge (loaded.resources.revisions);
          available.assets.merge (loaded.resources.assets);
          available.originals.merge (loaded.resources.originals);
          return loaded.root;
        }();
      const auto styled = preview_style (root, style.fragment, mode);
      if (!styled)
        {
          change.refused.push_back ({ target, styled.error () });
          continue;
        }
      const auto head = save_revision (tx, target, *styled, available);
      if (!head)
        return {};
      change.updates.push_back ({ target, *head });
    }
  return change;
}

std::optional<style_change>
apply_style (catalog_store &store, edit_events &events,
             std::span<const version_info> targets, const edit_style &style,
             paste_mode mode)
{
  catalog_write tx (store);
  auto change = _apply (store, tx, targets, style, mode);
  if (!change)
    return {};
  catalog_change notice;
  for (const auto &update : change->updates)
    notice.versions.push_back (update.before.id);
  tx.commit ();
  if (!notice.versions.empty ())
    events.publish (std::move (notice));
  return change;
}

facts_change
duplicate_with_style (catalog_store &store, edit_events &events,
                      std::span<const version_info> targets,
                      const edit_style &style, paste_mode mode)
{
  catalog_write tx (store);
  catalog_detail::record_scope scope;
  auto change = catalog_detail::observe (
      tx, scope,
      [&]
        {
          std::vector<version_info> copies;
          for (const auto &target : targets)
            {
              const auto id = catalog_detail::duplicate (tx, target.id, true);
              scope.versions.insert (id);
              scope.places.insert (id);
              copies.push_back ({ id, target.source, target.head });
            }
          const auto changes = _apply (store, tx, copies, style, mode);
          if (!changes)
            throw std::invalid_argument (
                "a photograph changed before duplication");
          if (!changes->refused.empty ())
            throw std::invalid_argument (
                explain (changes->refused.front ().reason));
        });
  catalog_detail::publish (tx, events, change);
  return change;
}

static bool
_restore (catalog_store &store, edit_events &events,
          const style_change &change, bool forward)
{
  catalog_write tx (store);
  catalog_change notice;
  for (const auto &[before, after, initial] : change.updates)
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
      if (initial)
        {
          const auto expected = forward ? initial->before : initial->after;
          const auto next = forward ? initial->after : initial->before;
          if (!statement (tx,
                          "UPDATE versions SET initial=nullif(?,0) WHERE id=? "
                          "AND initial IS nullif(?,0)",
                          next.value_or (revision_id{}).value, before.id.value,
                          expected.value_or (revision_id{}).value)
                   .run ())
            return false;
        }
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
