/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/edit_style.h"

#include <functional>
#include <map>

namespace dt
{
std::optional<style_id> preset_id (catalog_store &store,
                                   std::string_view operation,
                                   std::string_view name);
[[nodiscard]] bool remove_preset (catalog_write &tx,
                                  std::string_view operation, style_id id);
void save_preset (catalog_write &tx, std::string_view name,
                  const partial_settings &preset,
                  const revision_resources &resources,
                  const recipe_options &options,
                  std::string_view replace = {});
void save_color_preset (catalog_write &tx, std::string_view panel,
                        std::string_view name, const color_preset &preset,
                        const recipe_options &options,
                        std::string_view replace = {});
void check_preset_condition (const fact_condition &condition);
bool matches_preset (std::span<const fact_condition> conditions,
                     const metadata_fields &facts);
recipe_options recipe_settings (catalog_store &store,
                                std::string_view operation,
                                std::string_view name);
// management also needs the identities of presets hidden by their filter
using preset_ids = std::map<std::string, style_id>;
std::vector<std::string> matching_presets (catalog_store &store,
                                           std::string_view operation,
                                           const metadata_fields &facts,
                                           preset_ids *all = nullptr);
partial_settings capture_preset (const valid_edit &root, instance_id target,
                                 std::vector<std::string> keys, bool blend);
partial_settings builtin_preset (const operation_spec &spec,
                                 const operation_preset &entry);
bool eligible (const operation_preset &entry, const metadata_fields &facts,
               const operation_values &current,
               const revision_resources &resources);

struct owned_preset
{
  partial_settings settings;
  revision_resources resources;
  std::string name{};
};

// highest priority first, then the newest personal entry, then workflow
// defaults
std::optional<owned_preset> automatic_preset (catalog_store &store,
                                              std::string_view operation,
                                              const metadata_fields &facts);
std::optional<std::pair<std::string, color_preset>>
automatic_color_preset (catalog_store &store, std::string_view panel,
                        const metadata_fields &facts);
const char *workflow_preset_label (const operation_spec &spec,
                                   pixel_workflow choice);
pixel_workflow workflow (catalog_store &store);
void set_workflow (catalog_store &store, pixel_workflow choice,
                   bool per_camera = false,
                   std::string_view preferred_asset = {});
bool preset_naming (catalog_store &store);
void set_preset_naming (catalog_store &store, bool automatic);
settings preferred_settings (const operation_spec &spec,
                             const metadata_fields &facts, bool secondary,
                             input_kind kind, pixel_workflow choice,
                             bool per_camera);
settings preferred_settings (catalog_store &store, const operation_spec &spec,
                             const metadata_fields &facts, bool secondary,
                             input_kind kind = input_kind::rgb);

struct operation_asset
{
  std::string operation, field;
  pinned_asset file;
  std::string required_flag{};
};

struct initial_recipe
{
  valid_edit root;
  revision_resources resources;
  bool automatic;

  const instance *unbound (std::string_view operation,
                           std::string_view field) const;
  void supply (const operation_asset &asset);
};

// without a catalog, keep the decoder's facts and any installed fallback
// until the automatic choices are known. never keep the decoded pixels
struct deferred_defaults
{
  std::function<void (const initial_recipe &)> check_input{};
  std::optional<operation_asset> fallback{};
};

using prepared_defaults = std::variant<deferred_defaults, initial_recipe>;

initial_recipe apply_defaults (catalog_store &store, const valid_edit &basic,
                               const metadata_fields &facts);
struct reset_target
{
  version_info version;
  valid_edit defaults;
  std::optional<pinned_asset> output_profile{};
  source_geometry original{};
  prepared_defaults prepared{};
};

[[nodiscard]] std::optional<style_change>
reset_edits (catalog_store &store, edit_events &events,
             std::span<const reset_target> targets);

namespace catalog_detail
{
initial_recipe apply_defaults (catalog_store &store, const valid_edit &basic,
                               const metadata_fields &facts,
                               source_geometry original,
                               std::optional<bool> automatic_names = {});
revision_id save_initial (catalog_store &store, catalog_write &tx,
                          const version_info &version, const valid_edit &basic,
                          const metadata_fields &facts,
                          const std::optional<pinned_asset> &output_profile
                          = {},
                          source_geometry original = {},
                          const prepared_defaults &prepared = {});
void store_recipe (catalog_write &tx, std::string_view operation,
                   std::string_view name, std::span<const std::uint8_t> bytes,
                   const revision_resources &resources,
                   const recipe_options &options,
                   std::string_view replace = {});
}
}
