/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/style_file.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/edit_presets.h"
#include "catalog/portable.h"

namespace dt
{
static void
_transfer (catalog_store &from, catalog_store &to, const recipe_name &recipe,
           std::string_view replace = {})
{
  const auto &[operation, name] = recipe;
  const auto options = recipe_settings (from, operation, name);
  catalog_write tx (to);
  catalog_change change;
  revision_resources resources;
  std::vector<std::uint8_t> bytes;
  if (operation.empty ())
    {
      const auto style = load_style (from, name);
      if (style.fragment->stack.empty ())
        throw std::invalid_argument ("empty style");
      auto fragment = *style.fragment;
      resources = resolve_fragment (style.fragment, style.resources);
      const auto ids
          = catalog_detail::copy_references (tx, resources, false, change);
      for (auto &item : fragment.stack)
        catalog_detail::rebind_layer (item.params, ids);
      bytes = encode_fragment (checked (validate_fragment (
          std::move (fragment), style.fragment.choices ())));
    }
  else if (operation == input_color_panel || operation == output_color_panel)
    {
      const auto preset = load_color_preset (from, operation, name);
      bytes = encode_colors (preset.colors);
      const auto &[input, working, output] = preset.colors;
      for (const auto &id : { input ? input->icc : std::nullopt,
                              output ? output->profile : std::nullopt })
        if (id)
          resources.assets.emplace (*id, preset.profiles.at (*id));
    }
  else
    {
      auto preset = load_preset (from, operation, name, &resources);
      const auto ids
          = catalog_detail::copy_references (tx, resources, false, change);
      if (auto *layer = layer_of (preset.values); layer && layer->revision)
        catalog_detail::rebind_layer (preset.values, ids);
      bytes = encode_settings (preset);
    }
  catalog_detail::store_recipe (tx, operation, name, bytes, resources, options,
                                replace);
  tx.commit ();
}

void
export_recipe (const std::filesystem::path &file, catalog_store &store,
               const recipe_name &recipe)
{
  catalog_store package (std::filesystem::path{});
  statement snapshot (store,
                      "SELECT 1 FROM styles WHERE operation=? AND name=?",
                      recipe.operation, recipe.name);
  if (!snapshot.step ())
    throw std::invalid_argument ("missing recipe");
  _transfer (store, package, recipe);
  catalog_write tx (package);
  statement (
      tx, "CREATE TABLE portable_recipe(version INTEGER PRIMARY KEY) STRICT")
      .run ();
  statement (tx, "INSERT INTO portable_recipe VALUES(1)").run ();
  tx.commit ();
  package.backup (file);
}

static recipe_name
_manifest (catalog_store &package)
{
  statement row (package,
                 "SELECT operation,name FROM styles WHERE (SELECT COUNT(*) "
                 "FROM styles)=1 AND (SELECT version FROM portable_recipe)=1 "
                 "AND NOT EXISTS (SELECT 1 FROM locations)");
  if (!row.step () || statement (package, "PRAGMA foreign_key_check").step ())
    throw std::invalid_argument ("invalid recipe file");
  return { row.text (0), row.text (1) };
}

recipe_name
inspect_recipe (const std::filesystem::path &file)
{
  auto package = catalog_store::snapshot (file);
  return _manifest (package);
}

recipe_name
import_recipe (const std::filesystem::path &file, catalog_store &store,
               std::optional<std::string_view> expected_operation,
               std::optional<std::string_view> replace)
{
  auto package = catalog_store::snapshot (file);
  const auto recipe = _manifest (package);
  if (expected_operation && *expected_operation != recipe.operation)
    throw std::invalid_argument ("recipe belongs to a different module");
  if (replace && (!expected_operation || *replace != recipe.name))
    throw std::invalid_argument ("recipe changed before replacement");
  _transfer (package, store, recipe, replace.value_or (""));
  return recipe;
}
}
