/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "catalog/activity.h"
#include "catalog/catalog_schema/sql.h"
#include "core/bound_target.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>

namespace dt
{
namespace
{
statement::value
_value (const auto &value)
{
  return value ? statement::value{ *value } : statement::value{ nullptr };
}

}

std::optional<style_id>
preset_id (catalog_store &store, std::string_view operation,
           std::string_view name)
{
  statement row (store, "SELECT id FROM styles WHERE operation=? AND name=?",
                 operation, name);
  if (!row.step ())
    return {};
  return style_id{ row.integer (0) };
}

bool
remove_preset (catalog_write &tx, std::string_view operation, style_id id)
{
  return statement (tx, "DELETE FROM styles WHERE operation=? AND id=?",
                    operation, id.value)
             .run ()
         != 0;
}

void
check_preset_condition (const fact_condition &c)
{
  const auto field
      = std::ranges::find (camera_fields (), c.key, &camera_field::key);
  if (field == camera_fields ().end () || field->number == bool (c.pattern)
      || bool (c.pattern) == bool (c.low || c.high)
      || (c.low && !std::isfinite (*c.low))
      || (c.high && !std::isfinite (*c.high))
      || (c.low && c.high && *c.low > *c.high)
      || (c.pattern
          && (c.pattern->contains ('\0') || c.pattern->size () > 512)))
    throw std::invalid_argument ("invalid camera condition");
}

bool
matches_preset (std::span<const fact_condition> conditions,
                const metadata_fields &facts)
{
  if (matches (conditions, facts))
    return true;
  if (!facts.contains ("exif_make") && !facts.contains ("exif_model"))
    return false;
  auto original = facts;
  for (const auto *field : { "make", "model" })
    if (const auto i = facts.find (std::string ("exif_") + field);
        i != facts.end ())
      original[field] = i->second;
    else
      original.erase (field);
  return matches (conditions, original);
}

namespace
{
std::vector<fact_condition>
_conditions (catalog_store &store, std::int64_t key)
{
  statement rows (store,
                  "SELECT key,pattern,low,high FROM style_conditions WHERE "
                  "style=? ORDER BY rowid",
                  key);
  std::vector<fact_condition> conditions;
  while (rows.step ())
    {
      auto &c = conditions.emplace_back (rows.text (0));
      if (!rows.is_null (1))
        c.pattern = rows.text (1);
      if (!rows.is_null (2))
        c.low = rows.real (2);
      if (!rows.is_null (3))
        c.high = rows.real (3);
      check_preset_condition (c);
    }
  return conditions;
}
}

void
catalog_detail::store_recipe (catalog_write &tx, std::string_view operation,
                              std::string_view name,
                              std::span<const std::uint8_t> bytes,
                              const revision_resources &resources,
                              const recipe_options &options,
                              std::string_view replace)
{
  if (name.empty () || name.contains ('\0')
      || options.description.contains ('\0'))
    throw std::invalid_argument ("invalid recipe name or description");
  if (!replace.empty ()
      && !statement (tx, "DELETE FROM styles WHERE operation=? AND name=?",
                     operation, replace)
              .run ())
    throw std::invalid_argument ("missing recipe");
  std::int64_t key;
  {
    statement add (tx,
                   "INSERT INTO "
                   "styles(operation,name,description,edit,automatic,matching_"
                   "only,rank) VALUES(?,?,?,?,?,?,?) RETURNING id",
                   operation, name, options.description, bytes,
                   int (options.automatic), int (options.matching_only),
                   options.rank);
    add.step ();
    key = add.integer (0);
  }
  for (const auto &c : options.conditions)
    {
      check_preset_condition (c);
      statement (tx,
                 "INSERT INTO style_conditions(style,key,pattern,low,high) "
                 "VALUES(?,?,?,?,?)",
                 key, c.key, _value (c.pattern), _value (c.low),
                 _value (c.high))
          .run ();
    }
  store_resources (tx, resources);
  for (const auto &[id, asset] : resources.assets)
    statement (tx, "INSERT INTO style_assets(style,asset) VALUES(?,?)", key,
               id.bytes)
        .run ();
  for (const auto &[id, nested] : resources.revisions)
    statement (tx, "INSERT INTO style_refs(style,target) VALUES(?,?)", key,
               id.value)
        .run ();
}

void
save_preset (catalog_store &store, std::string_view name,
             const partial_settings &preset,
             const revision_resources &resources,
             const recipe_options &options, std::string_view replace)
{
  catalog_write tx (store);
  save_preset (tx, name, preset, resources, options, replace);
  tx.commit ();
}

void
save_preset (catalog_write &tx, std::string_view name,
             const partial_settings &preset,
             const revision_resources &resources,
             const recipe_options &options, std::string_view replace)
{
  const auto bytes = encode_settings (preset);
  const auto owned = resolve_preset (preset, resources);
  catalog_detail::store_recipe (tx, preset.values.name, name, bytes, owned,
                                options, replace);
}

partial_settings
load_preset (catalog_store &store, std::string_view operation,
             std::string_view name, revision_resources *resources)
{
  statement row (store,
                 "SELECT id,edit FROM styles WHERE operation=? AND name=?",
                 operation, name);
  if (!row.step ())
    throw std::invalid_argument ("missing preset");
  auto result = decode_settings (row.blob (1));
  if (result.values.name != operation)
    throw std::invalid_argument ("wrong preset operation");
  if (resources)
    *resources = resolve_preset (
        result, load_style_resources (store, row.integer (0)));
  return result;
}

recipe_options
recipe_settings (catalog_store &store, std::string_view operation,
                 std::string_view name)
{
  statement row (store,
                 "SELECT id,description,automatic,matching_only,rank FROM "
                 "styles WHERE operation=? AND name=?",
                 operation, name);
  if (!row.step ())
    throw std::invalid_argument ("missing recipe");
  return { row.text (1), bool (row.integer (2)), bool (row.integer (3)),
           row.integer (4), _conditions (store, row.integer (0)) };
}

std::vector<std::string>
matching_presets (catalog_store &store, std::string_view operation,
                  const metadata_fields &facts, preset_ids *all)
{
  statement rows (store,
                  "SELECT id,name,matching_only FROM styles WHERE operation=? "
                  "ORDER BY name",
                  operation);
  std::vector<std::string> result;
  if (all)
    all->clear ();
  while (rows.step ())
    {
      const auto id = rows.integer (0);
      if (all)
        all->emplace_hint (all->end (), rows.text (1), style_id{ id });
      if (!rows.integer (2) || matches_preset (_conditions (store, id), facts))
        result.push_back (rows.text (1));
    }
  return result;
}

partial_settings
capture_preset (const valid_edit &root, instance_id target,
                std::vector<std::string> keys, bool blend)
{
  const auto *item = find_instance (*root, target);
  if (!item)
    throw std::invalid_argument ("missing preset instance");
  partial_settings result{ item->params, std::move (keys), item->enabled };
  if (operation (item->params.name).adapt_mosaic)
    result.source_mosaic = root->input.kind;
  if (item->name_edited)
    result.edited_name = item->name;
  if (blend)
    {
      result.blend = preset_blend{
        target,         item->coverage,     {}, item->opacity, item->mode,
        item->blend_ev, item->blend_enabled
      };
      if (item->coverage)
        for (const auto id : mask_closure (root->masks, { *item->coverage }))
          {
            const auto &form = root->masks.at (id);
            if (form.producer != target)
              throw std::invalid_argument (
                  "save a style including the linked mask producer");
            result.blend->masks.emplace (id, form);
          }
    }
  return result;
}

partial_settings
builtin_preset (const operation_spec &spec, const operation_preset &entry)
{
  partial_settings result{ preset (spec.name, entry), entry.keys,
                           entry.options.enabled };
  if (const auto blend = entry.options.blend)
    result.blend = blend ();
  else if (spec.reads == picture::rgb && spec.preserves_frame ()
           && entry.keys.size () == spec.fields.size ())
    result.blend.emplace ();
  return result;
}

bool
eligible (const operation_preset &entry, const metadata_fields &facts,
          const operation_values &current, const revision_resources &resources)
{
  if (entry.options.available && !entry.options.available (current, resources))
    return false;
  if (!entry.options.camera)
    return true;
  const auto &camera = *entry.options.camera;
  std::vector<fact_condition> conditions{ { "kind", "raw" } };
  if (*camera.maker)
    conditions.push_back ({ "make", std::string ("*") + camera.maker + "*" });
  if (*camera.model)
    conditions.push_back ({ "model", camera.model });
  if (camera.iso_min > 0 || camera.iso_max < std::numeric_limits<float>::max ()
      || facts.contains ("iso"))
    conditions.push_back ({ "iso", {}, camera.iso_min, camera.iso_max });
  return matches_preset (conditions, facts);
}

static auto
_automatic (catalog_store &store, std::string_view operation,
            const metadata_fields &facts, auto load)
    -> std::optional<decltype (load (std::string{}))>
{
  statement rows (store,
                  "SELECT id,name FROM styles WHERE automatic AND operation=? "
                  "ORDER BY rank DESC,id DESC",
                  operation);
  while (rows.step ())
    if (matches_preset (_conditions (store, rows.integer (0)), facts))
      return load (rows.text (1));
  return {};
}

std::optional<owned_preset>
automatic_preset (catalog_store &store, std::string_view operation,
                  const metadata_fields &facts)
{
  if (const auto marker = facts.find ("neural_restore");
      marker != facts.end () && marker->second == "raw-denoise")
    if (const auto *spec = find_operation (operation);
        spec && spec->sensor_denoise)
      return {};
  return _automatic (store, operation, facts,
                     [&] (std::string name)
                       {
                         owned_preset selected{};
                         selected.name = std::move (name);
                         selected.settings
                             = load_preset (store, operation, selected.name,
                                            &selected.resources);
                         return selected;
                       });
}

std::optional<std::pair<std::string, color_preset>>
automatic_color_preset (catalog_store &store, std::string_view panel,
                        const metadata_fields &facts)
{
  return _automatic (
      store, panel, facts, [&] (const std::string &name)
        { return std::pair{ name, load_color_preset (store, panel, name) }; });
}

const char *
workflow_preset_label (const operation_spec &spec, pixel_workflow choice)
{
  if (spec.workflow == choice
      || (choice < pixel_workflow::display
          && (spec.scene_default || spec.scene_workflow_preset)))
    return choice == pixel_workflow::display ? N_ ("display-referred default")
                                             : N_ ("scene-referred default");
  return nullptr;
}

static pixel_workflow
_workflow (const auto &settings)
{
  const auto current = settings.find ("default");
  if (current == settings.end ())
    return pixel_workflow::sigmoid;
  const auto value = fact_number (current->second);
  if (!value || *value < 0 || *value > int (pixel_workflow::none)
      || *value != std::floor (*value))
    throw std::invalid_argument ("invalid pixel workflow");
  return pixel_workflow (int (*value));
}

pixel_workflow
workflow (catalog_store &store)
{
  return _workflow (saved_settings (store, "workflow"));
}

bool
preset_naming (catalog_store &store)
{
  return !saved_settings (store, "workflow").contains ("manual_names");
}

void
set_preset_naming (catalog_store &store, bool automatic)
{
  if (automatic != preset_naming (store))
    save_setting (store, "workflow", "manual_names",
                  automatic ? std::nullopt
                            : std::optional<std::string>{ "1" });
}

void
set_workflow (catalog_store &store, pixel_workflow choice, bool per_camera,
              std::string_view preferred_asset)
{
  auto options = saved_settings (store, "workflow");
  if (choice == _workflow (options)
      && per_camera == options.contains ("per_camera")
      && preferred_asset == options["asset"])
    return;
  catalog_write tx (store);
  statement (tx,
             "INSERT INTO saved_settings(kind,name,value) "
             "VALUES('workflow','default',?) ON CONFLICT DO UPDATE SET "
             "value=excluded.value",
             std::to_string (int (choice)))
      .run ();
  if (per_camera)
    statement (tx,
               "INSERT INTO saved_settings "
               "VALUES('workflow','per_camera','1') ON CONFLICT DO NOTHING")
        .run ();
  else
    statement (tx, "DELETE FROM saved_settings WHERE kind='workflow' AND "
                   "name='per_camera'")
        .run ();
  if (!preferred_asset.empty ())
    statement (tx,
               "INSERT INTO saved_settings VALUES('workflow','asset',?) ON "
               "CONFLICT DO UPDATE SET value=excluded.value",
               preferred_asset)
        .run ();
  else
    statement (tx, "DELETE FROM saved_settings WHERE kind='workflow' AND "
                   "name='asset'")
        .run ();
  tx.commit ();
}

settings
preferred_settings (catalog_store &store, const operation_spec &spec,
                    const metadata_fields &facts, bool secondary,
                    input_kind kind)
{
  const auto options = saved_settings (store, "workflow");
  return preferred_settings (spec, facts, secondary, kind, _workflow (options),
                             options.contains ("per_camera"));
}

settings
preferred_settings (const operation_spec &spec, const metadata_fields &facts,
                    bool secondary, input_kind kind, pixel_workflow choice,
                    bool per_camera)
{
  if (!spec.preferred)
    return defaults (spec.name);
  const auto get = [&] (const char *key) -> std::string_view
    {
      const auto i = facts.find (key);
      return i == facts.end () ? std::string_view{} : i->second;
    };
  const preset_context context{
    get ("make"),
    get ("model"),
    get ("exif_make"),
    get ("exif_model"),
    secondary,
    per_camera,
    float (fact_number (get ("exposure_bias")).value_or (0)),
    kind,
    kind != input_kind::rgb && choice < pixel_workflow::display,
    float (fact_number (get ("baseline_exposure")).value_or (0))
  };
  return { spec.name, spec.preferred (context) };
}

initial_recipe
apply_defaults (catalog_store &store, const valid_edit &basic,
                const metadata_fields &facts)
{
  return catalog_detail::apply_defaults (store, basic, facts, {});
}

initial_recipe
catalog_detail::apply_defaults (catalog_store &store, const valid_edit &basic,
                                const metadata_fields &facts,
                                source_geometry original,
                                std::optional<bool> automatic_names)
{
  const auto options = saved_settings (store, "workflow");
  const auto chosen = _workflow (options);
  const bool naming
      = automatic_names.value_or (!options.contains ("manual_names"));
  const bool scene
      = chosen != pixel_workflow::display && chosen != pixel_workflow::none;
  const bool sensor = basic->input.kind != input_kind::rgb;
  initial_recipe result{ basic, {}, false };
  result.resources.originals.try_emplace (basic->source);
  const auto name_builtin
      = [&] (const instance &item, const operation_spec &spec)
    {
      if (!naming || !item.enabled || !item.name.empty ())
        return;
      if (const auto *label = workflow_preset_label (spec, chosen))
        result.root
            = checked (name_preset (result.root, item.id, label, true));
    };
  std::set<std::string> pending;
  if (sensor)
    {
      for (const auto &item : basic->stack)
        {
          const auto &spec = operation (item.params.name);
          if (spec.scene_default)
            {
              if (!scene)
                {
                  result.root
                      = checked (remove_instance (*result.root, item.id));
                  continue;
                }
              result.automatic = true;
            }
          name_builtin (item, spec);
        }
      if (chosen != pixel_workflow::none)
        for (const auto *spec : operations ())
          if (spec->workflow == chosen)
            pending.emplace (spec->name);
    }
  statement rows (store, "SELECT DISTINCT operation FROM styles WHERE "
                         "automatic AND operation<>''");
  while (rows.step ())
    pending.insert (rows.text (0));
  for (const auto &name : pending)
    {
      if (color_panel_name (name))
        {
          if (auto selected = automatic_color_preset (store, name, facts))
            {
              auto &preset = selected->second;
              auto colors
                  = resolve_color_preset (name, preset.colors, basic->color);
              if (auto &output = colors.output)
                {
                  const auto icc = output->profile
                                       ? std::optional (preset.profiles.at (
                                             *output->profile))
                                       : std::nullopt;
                  output->target.peak
                      = bind_target (output->target, icc).settings.peak;
                }
              result.root = checked (
                  validate_order (with_colors (*result.root, colors)));
              result.resources.assets.merge (preset.profiles);
              result.automatic = true;
            }
          continue;
        }
      const auto *spec = find_operation (name);
      if (!spec)
        throw std::invalid_argument ("unknown image operation: " + name);
      const auto kind = basic->input.kind;
      if ((!sensor && spec->adapt_mosaic)
          || (kind == input_kind::linear_raw
              && spec->formats (kind).reads == picture::mosaic))
        continue;
      auto selected = automatic_preset (store, name, facts);
      if (!selected && !(sensor && spec->workflow == chosen))
        continue;
      const auto &stack = result.root->stack;
      const auto item = std::ranges::find_if (
          stack, [&] (const instance &op) { return op.params.name == name; });
      instance_id target{};
      if (item == stack.end ())
        {
          for (const auto &op : stack)
            target.value = std::max (target.value, op.id.value);
          if (target.value == INT64_MAX)
            throw std::invalid_argument ("no unused instance identities");
          ++target.value;
          auto params = preferred_settings (*spec, facts, false, kind, chosen,
                                            options.contains ("per_camera"));
          if (selected && layer_of (selected->settings.values))
            params = selected->settings.values;
          result.root = checked (
              insert_default (*result.root, { target, std::move (params) }));
        }
      else
        target = item->id;
      if (selected)
        {
          result.root = checked (
              apply_preset (*result.root, target, selected->settings));
          // auto-apply keeps authored names even when automatic naming is off
          // (568e41788a src/common/presets.c:1903-1908)
          const auto &edited = selected->settings.edited_name;
          result.root = checked (
              name_preset (result.root, target, std::move (selected->name),
                           naming || !edited.empty (), edited));
          result.resources.assets.merge (selected->resources.assets);
          result.resources.revisions.merge (selected->resources.revisions);
          result.resources.originals.merge (selected->resources.originals);
        }
      else
        name_builtin (present (find_instance (*result.root, target)), *spec);
      result.automatic = true;
    }
  if (requires_frame (result.root))
    {
      if (!original.bounds.width)
        original = imported_geometry (facts, result.root->input.kind);
      checked (check_frame (result.root, original));
    }
  return result;
}

const instance *
initial_recipe::unbound (std::string_view name, std::string_view field) const
{
  for (const auto &item : root->stack)
    if (item.enabled && item.params.name == name
        && !item.params.get<std::optional<asset_id>> (field))
      return &item;
  return nullptr;
}

void
initial_recipe::supply (const operation_asset &asset)
{
  if (const auto *item = unbound (asset.operation, asset.field))
    {
      if (!asset.required_flag.empty ()
          && !item->params.get<bool> (asset.required_flag))
        return;
      auto bound = item->params;
      const auto id = asset.file.id ();
      bound.fields.at (asset.field) = id;
      resources.assets.emplace (id, asset.file);
      root = checked (apply_preset (*root, item->id,
                                    { std::move (bound), { asset.field } }));
    }
}

revision_id
catalog_detail::save_initial (
    catalog_store &store, catalog_write &tx, const version_info &version,
    const valid_edit &basic, const metadata_fields &facts,
    const std::optional<pinned_asset> &output_profile,
    source_geometry original, const prepared_defaults &prepared)
{
  const auto *recipe = std::get_if<initial_recipe> (&prepared);
  auto result
      = recipe ? *recipe : apply_defaults (store, basic, facts, original);
  if (const auto *pending = std::get_if<deferred_defaults> (&prepared))
    {
      if (pending->check_input)
        pending->check_input (result);
      if (pending->fallback)
        result.supply (*pending->fallback);
    }
  if (output_profile)
    result.resources.assets.emplace (output_profile->id (), *output_profile);
  const auto saved
      = save_revision (tx, version, result.root, result.resources);
  if (!saved)
    throw std::logic_error ("lost initial version");
  mark_initial (tx, version.id, result.automatic);
  return *saved;
}

std::optional<style_change>
reset_edits (catalog_store &store, edit_events &events,
             std::span<const reset_target> targets)
{
  catalog_write tx (store);
  catalog_change notice;
  style_change change;
  for (const auto &[version, basic, profile, original, prepared] : targets)
    {
      statement row (store,
                     "SELECT initial FROM versions WHERE id=? AND source=? "
                     "AND head IS nullif(?,0) AND removed=0",
                     version.id.value, version.source.bytes,
                     version.head.value_or (revision_id{}).value);
      if (!row.step ())
        return {};
      const auto old = row.is_null (0)
                           ? std::nullopt
                           : std::optional (revision_id{ row.integer (0) });
      const auto saved = catalog_detail::save_initial (
          store, tx, version, basic, read_metadata (store, version.source),
          profile, original, prepared);
      change.updates.push_back (
          { version, saved,
            facts_change::delta<std::optional<revision_id>>{ old, saved } });
      notice.versions.push_back (version.id);
    }
  tx.commit ();
  if (!notice.versions.empty ())
    events.publish (std::move (notice));
  return change;
}
}
