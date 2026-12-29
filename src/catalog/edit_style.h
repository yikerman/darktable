/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"
#include "catalog/revision.h"
#include "ir/edit_codec.h"

#include <string_view>

namespace dt
{
// read only the immutable facts of the source, never a version's overrides
source_geometry imported_geometry (const metadata_fields &source,
                                   input_kind kind);

struct recipe_options
{
  std::string description{};
  bool automatic = false, matching_only = false;
  std::int64_t rank = 0;
  std::vector<fact_condition> conditions{};
  bool operator== (const recipe_options &) const = default;
};

// a preset changes some settings of an instance of its operation
void save_preset (catalog_store &store, std::string_view name,
                  const partial_settings &preset,
                  const revision_resources &resources = {},
                  const recipe_options &options = {},
                  std::string_view replace = {});
partial_settings load_preset (catalog_store &store, std::string_view operation,
                              std::string_view name,
                              revision_resources *resources = nullptr);
std::vector<std::string> preset_names (catalog_store &store,
                                       std::string_view operation);

// some colors of a document, with the profiles that they name. the panel of
// these colors stands for the operation
inline constexpr char input_color_panel[] = "colorin";
inline constexpr char output_color_panel[] = "colorout";

inline bool
color_panel_name (std::string_view name)
{
  return name == input_color_panel || name == output_color_panel;
}

struct color_preset
{
  color_change colors;
  std::map<asset_id, pinned_asset> profiles{};
};
// an empty change means to use this panel's defaults on the target photo
color_change resolve_color_preset (std::string_view panel,
                                   const color_change &colors,
                                   const input_color &initial);
// compare settings and asset identities without reading every profile
std::vector<std::pair<std::string, color_change>>
color_presets (catalog_store &store, std::string_view panel);
void save_color_preset (catalog_store &store, std::string_view panel,
                        std::string_view name, const color_preset &preset,
                        const recipe_options &options = {},
                        std::string_view replace = {});
color_preset load_color_preset (catalog_store &store, std::string_view panel,
                                std::string_view name);

// the target keeps its own original, working space and output profile
struct edit_style
{
  valid_fragment fragment;
  revision_resources resources;
};

void save_style (catalog_store &store, std::string_view name,
                 const valid_fragment &fragment,
                 const revision_resources &resources = {},
                 const recipe_options &options = {},
                 std::string_view replace = {});
edit_style load_style (catalog_store &store, std::string_view name);
bool remove_style (catalog_store &store, std::string_view name,
                   std::string_view operation = {});
struct style_id
{
  std::int64_t value;
};
std::vector<style_id>
freeze_styles (catalog_store &store,
               std::optional<std::span<const std::string>> selection = {});
[[nodiscard]] bool remove_styles (catalog_store &store,
                                  std::span<const style_id> styles);
std::vector<std::string> style_names (catalog_store &store,
                                      std::string_view filter = {});
std::vector<version_info> freeze_style_targets (catalog_store &store,
                                                const browse_targets &targets);

enum class paste_mode
{
  append,
  overwrite
};

edit_style
copy_parts (const valid_edit &root, const revision_resources &resources,
            const std::optional<std::set<instance_id>> &selection = {});
edit_style choose_parts (const edit_style &style,
                         const std::set<instance_id> &selection);
edit_style select_style (const edit_style &style, const part_selection &keep,
                         const edit_style *history = nullptr,
                         const part_selection &update = {});

// bind reset instructions at capture, before leaving the catalog
[[nodiscard]] std::expected<edit_style, edit_error>
resolve_style (catalog_store &store, version_id version,
               const valid_edit &root, const edit_style &style,
               paste_mode mode);
[[nodiscard]] edit_change preview_style (const valid_edit &root,
                                         const valid_fragment &style,
                                         paste_mode mode);

[[nodiscard]] edit_change preview_styles (const valid_edit &root,
                                          std::span<const edit_style> styles,
                                          paste_mode mode,
                                          revision_resources &available);

[[nodiscard]] edit_change
preview_styles (catalog_store &store, version_id version,
                const valid_edit &root, std::span<const edit_style> styles,
                paste_mode mode, revision_resources &available);

struct style_change
{
  struct update
  {
    version_info before;
    revision_id after;
    std::optional<facts_change::delta<std::optional<revision_id>>> initial{};
  };
  struct refusal
  {
    version_info target;
    edit_error reason;
  };
  std::vector<update> updates;
  // of targets that the style does not fit. they stay as they are
  std::vector<refusal> refused{};
};

// a conflict leaves all heads unchanged and publishes nothing
// overwrite clears the destination once, then appends the remaining styles
[[nodiscard]] std::optional<style_change>
apply_styles (catalog_store &store, edit_events &events,
              std::span<const version_info> targets,
              std::span<const edit_style> styles, paste_mode mode);
[[nodiscard]] std::optional<style_change>
compress_history (catalog_store &store, edit_events &events,
                  std::span<const version_info> targets);
[[nodiscard]] std::optional<style_change>
apply_style (catalog_store &store, edit_events &events,
             std::span<const version_info> targets, const edit_style &style,
             paste_mode mode = paste_mode::append);
// one new version per target and style
[[nodiscard]] facts_change
duplicate_with_styles (catalog_store &store, edit_events &events,
                       std::span<const version_info> targets,
                       std::span<const edit_style> styles, paste_mode mode);
[[nodiscard]] facts_change
duplicate_with_style (catalog_store &store, edit_events &events,
                      std::span<const version_info> targets,
                      const edit_style &style, paste_mode mode);
[[nodiscard]] bool redo_style (catalog_store &store, edit_events &events,
                               const style_change &change);
[[nodiscard]] bool undo_style (catalog_store &store, edit_events &events,
                               const style_change &change);

namespace catalog_detail
{
std::map<source_id, input_kind>
missing_style_frames (catalog_store &store,
                      std::span<const version_info> targets,
                      const edit_style &style);
[[nodiscard]] std::optional<style_change>
apply_styles (catalog_store &store, edit_events &events,
              std::span<const version_info> targets,
              std::span<const edit_style> styles, paste_mode mode,
              const std::map<source_id, source_geometry> &originals);
}
}
