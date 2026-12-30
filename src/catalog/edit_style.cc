/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/edit_presets.h"
#include "core/grid.h"

#include <algorithm>
#include <charconv>

namespace dt
{
static source_geometry
_imported_geometry (const metadata_fields &source, bool sensor)
{
  const auto get = [&] (const char *key) -> int
    {
      const auto found = source.find (key);
      if (found == source.end ())
        return -1;
      const auto &value = found->second;
      const auto end = value.data () + value.size ();
      int n;
      const auto [at, error] = std::from_chars (value.data (), end, n);
      return error == std::errc{} && at == end ? n : -1;
    };
  const pixel_rect full{ 0, 0, get ("full_width"), get ("full_height") };
  const pixel_rect shown{ 0, 0, get ("width"), get ("height") };
  int orientation = get ("exif_orientation");
  // older RGB imports recorded both sides of EXIF orientation. only the
  // exchange of axes can affect an extent
  if (orientation < 0 && !sensor && full.width != full.height)
    {
      if (shown == full)
        orientation = 1;
      else if (shown.width == full.height && shown.height == full.width)
        orientation = 6;
    }
  if (orientation < 1 || orientation > 8 || full.width <= 0
      || full.height <= 0)
    return {};
  if (!sensor)
    {
      if (shown.width <= 0 || shown.height <= 0)
        return {};
      // shown can already include the camera crop, which the edit applies
      return { grid_map (full, orientation).bounds (), full, orientation };
    }
  const pixel_rect active{ get ("active_x"), get ("active_y"),
                           get ("active_width"), get ("active_height") };
  const int pivot = get ("fuji_rotation_pos");
  if (active.x < 0 || active.y < 0 || active.width <= 0 || active.height <= 0
      || active.x > full.width - active.width
      || active.y > full.height - active.height || pivot < 0
      || (pivot && (pivot < 3 || pivot > active.width - 3)))
    return {};
  return { full, active, orientation, pivot };
}

source_geometry
imported_geometry (const metadata_fields &source, input_kind kind)
{
  return _imported_geometry (source, kind != input_kind::rgb);
}

static void
_check_panel (std::string_view panel, const color_change &colors)
{
  if (!color_panel_name (panel)
      || (panel == input_color_panel && colors.output)
      || (panel == output_color_panel && (colors.input || colors.working)))
    throw std::invalid_argument ("invalid color preset");
}

color_change
resolve_color_preset (std::string_view panel, const color_change &colors,
                      const input_color &initial)
{
  if (colors != color_change{})
    return colors;
  if (panel == input_color_panel)
    return { .input = initial, .working = default_working };
  return { .output = output_color{ edit{}.output } };
}

std::vector<std::pair<std::string, color_change>>
color_presets (catalog_store &store, std::string_view panel)
{
  statement rows (
      store, "SELECT name,edit FROM styles WHERE operation=? ORDER BY name",
      panel);
  std::vector<std::pair<std::string, color_change>> result;
  while (rows.step ())
    {
      auto colors = decode_colors (rows.blob (1));
      _check_panel (panel, colors);
      result.emplace_back (rows.text (0), std::move (colors));
    }
  return result;
}

void
save_color_preset (catalog_store &store, std::string_view panel,
                   std::string_view name, const color_preset &preset,
                   const recipe_options &options, std::string_view replace)
{
  catalog_write tx (store);
  save_color_preset (tx, panel, name, preset, options, replace);
  tx.commit ();
}

void
save_color_preset (catalog_write &tx, std::string_view panel,
                   std::string_view name, const color_preset &preset,
                   const recipe_options &options, std::string_view replace)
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
  catalog_detail::store_recipe (tx, panel, name, encode_colors (preset.colors),
                                used, options, replace);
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

std::vector<style_id>
freeze_styles (catalog_store &store,
               std::optional<std::span<const std::string>> selection)
{
  std::vector<style_id> ids;
  if (selection)
    for (const auto &name : *selection)
      {
        statement row (store,
                       "SELECT id FROM styles WHERE operation='' AND name=?",
                       name);
        if (!row.step ())
          return {};
        ids.push_back ({ row.integer (0) });
      }
  else
    {
      statement rows (store, "SELECT id FROM styles WHERE operation=''");
      while (rows.step ())
        ids.push_back ({ rows.integer (0) });
    }
  return ids;
}

bool
remove_styles (catalog_store &store, std::span<const style_id> styles)
{
  catalog_write tx (store);
  for (const auto id : styles)
    if (!statement (tx, "DELETE FROM styles WHERE operation='' AND id=?",
                    id.value)
             .run ())
      return false;
  tx.commit ();
  return true;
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
style_names (catalog_store &store, std::string_view filter)
{
  if (filter.empty ())
    return preset_names (store, "");
  statement rows (store,
                  "SELECT name FROM styles WHERE operation='' AND (name LIKE "
                  "?1 OR description LIKE ?1) ORDER BY name",
                  "%" + std::string (filter) + "%");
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

edit_style
copy_parts (const valid_edit &root, const revision_resources &resources,
            const std::optional<std::set<instance_id>> &selection)
{
  edit_style source{ checked (detach (root)), resources };
  if (selection)
    return choose_parts (source, *selection);
  part_selection chosen;
  for (const auto &item : source.fragment->stack)
    if (!operation (item.params.name).unsafe_copy)
      chosen.include.insert (item.id);
  return select_style (source, chosen);
}

edit_style
choose_parts (const edit_style &style, const std::set<instance_id> &selection)
{
  auto reset = style.fragment.choices ().reset;
  std::erase_if (reset,
                 [&] (instance_id id) { return !selection.contains (id); });
  return select_style (style, { selection, std::move (reset),
                                !style.fragment.choices ().order.empty () });
}

static void
_include (revision_resources &all, const revision_resources &added)
{
  all.revisions.insert_range (added.revisions);
  all.assets.insert_range (added.assets);
  all.originals.insert_range (added.originals);
}

edit_style
select_style (const edit_style &style, const part_selection &keep,
              const edit_style *history, const part_selection &update)
{
  auto fragment = checked (
      update_fragment (style.fragment, keep,
                       history ? history->fragment : style.fragment, update));
  if (fragment->stack.empty ())
    throw std::invalid_argument ("no edits to copy");
  auto available = style.resources;
  if (history)
    _include (available, history->resources);
  return { fragment, resolve_fragment (fragment, available) };
}

std::expected<edit_style, edit_error>
resolve_style (catalog_store &store, version_id version,
               const valid_edit &root, const edit_style &style,
               paste_mode mode)
{
  const auto &choices = style.fragment.choices ();
  if (choices.reset.empty ())
    return style;
  auto parts = *style.fragment;
  auto available = style.resources;
  const auto facts = read_metadata (store, root->source);
  const bool sensor = root->input.kind != input_kind::rgb;
  std::optional<revision_closure> initial;
  const auto from_initial = [&] (const operation_spec &spec)
    {
      return spec.initial
             && (!spec.preferred || spec.adapt_mosaic
                 || (spec.scene_default
                     && !facts.contains ("baseline_exposure")
                     && workflow (store) < pixel_workflow::display));
    };
  if (sensor
      && std::ranges::any_of (parts.stack,
                              [&] (const auto &item)
                                {
                                  return choices.reset.contains (item.id)
                                         && from_initial (
                                             operation (item.params.name));
                                }))
    {
      statement row (store,
                     "SELECT initial FROM versions WHERE id=? AND source=? "
                     "AND initial IS NOT NULL",
                     version.value, root->source.bytes);
      if (row.step ())
        initial = load_owned_revision (store, revision_id{ row.integer (0) });
    }
  std::set<std::string> seen;
  if (mode == paste_mode::append)
    for (const auto &item : root->stack)
      seen.insert (item.params.name);
  for (auto &item : parts.stack)
    {
      const auto &spec = operation (item.params.name);
      const bool secondary
          = !seen.insert (spec.name).second && spec.can_store_multiple ();
      if (!choices.reset.contains (item.id))
        continue;
      item.params = preferred_settings (store, spec, facts, secondary,
                                        root->input.kind);
      // older originals have no recorded baseline. The initial edit still
      // carries the settings derived from that sensor
      if (initial && from_initial (spec)
          && (!spec.scene_default || !secondary))
        if (const auto it = std::ranges::find_if (
                initial->root->stack, [&] (const instance &i)
                  { return i.params.name == spec.name; });
            it != initial->root->stack.end ())
          {
            item.params = it->params;
            _include (available, initial->resources);
          }
      if (const auto preset = automatic_preset (store, spec.name, facts))
        {
          preset->settings.apply (item.params, root->input.kind);
          _include (available, preset->resources);
        }
    }
  const auto resolved = validate_fragment (
      std::move (parts),
      { .order = choices.order, .source_mosaic = choices.source_mosaic });
  if (!resolved)
    return std::unexpected (resolved.error ());
  return edit_style{ *resolved, resolve_fragment (*resolved, available) };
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
                            && !spec.preserve_on_overwrite;
                   });
  std::erase_if (fresh.masks, [&] (const auto &part)
                   { return !find_instance (fresh, part.second.producer); });
  return overwrite_operations (std::move (fresh), root, style);
}

edit_change
preview_styles (const valid_edit &root, std::span<const edit_style> styles,
                paste_mode mode, revision_resources &available)
{
  auto result = root;
  for (const auto &style : styles)
    {
      if (style.fragment->stack.empty ())
        throw std::invalid_argument ("empty style");
      auto next = preview_style (result, style.fragment, mode);
      if (!next)
        return next;
      result = *next;
      mode = paste_mode::append;
    }
  for (const auto &style : styles)
    _include (available, style.resources);
  return result;
}

edit_change
preview_styles (catalog_store &store, version_id version,
                const valid_edit &root, std::span<const edit_style> styles,
                paste_mode mode, revision_resources &available)
{
  auto result = root;
  revision_resources captured;
  for (const auto &style : styles)
    {
      std::optional<edit_style> bound;
      if (!style.fragment.choices ().reset.empty ())
        {
          auto ready = resolve_style (store, version, result, style, mode);
          if (!ready)
            return std::unexpected (ready.error ());
          bound = *std::move (ready);
        }
      auto next = preview_styles (result, { bound ? &*bound : &style, 1 },
                                  mode, captured);
      if (!next)
        return next;
      result = *next;
      mode = paste_mode::append;
    }
  _include (available, captured);
  return result;
}

static edit_change
_preview (catalog_store &store, const version_info &target,
          std::span<const edit_style> styles, paste_mode mode,
          revision_resources &available)
{
  if (!target.head)
    {
      available.originals.try_emplace (target.source);
      edit image{};
      image.source = target.source;
      return preview_styles (store, target.id,
                             checked (validate_order (std::move (image))),
                             styles, mode, available);
    }
  auto loaded = load_owned_revision (store, *target.head);
  available = std::move (loaded.resources);
  return preview_styles (store, target.id, loaded.root, styles, mode,
                         available);
}

std::map<source_id, input_kind>
catalog_detail::missing_style_frames (catalog_store &store,
                                      std::span<const version_info> targets,
                                      const edit_style &style)
{
  std::map<source_id, input_kind> missing;
  for (const auto &target : targets)
    {
      if (missing.contains (target.source))
        continue;
      // only older imports need to load a revision before the transaction
      const auto fields = read_metadata (store, target.source);
      if (const auto kind = fields.find ("kind");
          kind != fields.end ()
          && _imported_geometry (fields, kind->second == "raw").bounds.width)
        continue;
      revision_resources available;
      const auto next = _preview (store, target, { &style, 1 },
                                  paste_mode::append, available);
      if (next && requires_frame (*next)
          && !imported_geometry (fields, (*next)->input.kind).bounds.width)
        missing.emplace (target.source, (*next)->input.kind);
    }
  return missing;
}

static std::optional<style_change>
_apply (catalog_store &store, catalog_write &tx,
        std::span<const version_info> targets,
        std::span<const edit_style> styles, paste_mode mode,
        const std::map<source_id, source_geometry> &originals = {})
{
  style_change change;
  for (const auto &target : targets)
    {
      if (const auto current = find_version (store, target.id);
          !current || current->source != target.source
          || current->head != target.head)
        return {};
      if (styles.empty () && !target.head)
        continue;
      revision_resources available;
      auto styled = _preview (store, target, styles, mode, available);
      if (styled && !styles.empty () && requires_frame (*styled))
        {
          const auto frame = originals.find (target.source);
          styled = check_frame (
              *styled,
              frame != originals.end ()
                  ? frame->second
                  : imported_geometry (read_metadata (store, target.source),
                                       (*styled)->input.kind));
        }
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
  return apply_styles (store, events, targets, { &style, 1 }, mode);
}

std::optional<style_change>
compress_history (catalog_store &store, edit_events &events,
                  std::span<const version_info> targets)
{
  // an immutable edit already contains only the last state of each instance.
  // checkpoint it without dropping revisions still needed for undo or layers
  return apply_styles (store, events, targets, {}, paste_mode::append);
}

std::optional<style_change>
apply_styles (catalog_store &store, edit_events &events,
              std::span<const version_info> targets,
              std::span<const edit_style> styles, paste_mode mode)
{
  return catalog_detail::apply_styles (store, events, targets, styles, mode,
                                       {});
}

std::optional<style_change>
catalog_detail::apply_styles (
    catalog_store &store, edit_events &events,
    std::span<const version_info> targets, std::span<const edit_style> styles,
    paste_mode mode, const std::map<source_id, source_geometry> &originals)
{
  catalog_write tx (store);
  auto change = _apply (store, tx, targets, styles, mode, originals);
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
  return duplicate_with_styles (store, events, targets, { &style, 1 }, mode);
}

facts_change
duplicate_with_styles (catalog_store &store, edit_events &events,
                       std::span<const version_info> targets,
                       std::span<const edit_style> styles, paste_mode mode)
{
  catalog_write tx (store);
  catalog_detail::record_scope scope;
  auto change = catalog_detail::observe (
      tx, scope,
      [&]
        {
          for (const auto &target : targets)
            for (const auto &style : styles)
              {
                const auto id
                    = catalog_detail::duplicate (tx, target.id, true);
                scope.versions.insert (id);
                scope.places.insert (id);
                const version_info copy{ id, target.source, target.head };
                const auto changes
                    = _apply (store, tx, { &copy, 1 }, { &style, 1 }, mode);
                if (!changes)
                  throw std::invalid_argument (
                      "a photograph changed before duplication");
                if (!changes->refused.empty ())
                  throw std::invalid_argument (
                      explain (changes->refused.front ().reason));
              }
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
