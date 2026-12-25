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
// a preset changes some settings of an instance of its operation
void save_preset (catalog_store &store, std::string_view name,
                  const partial_settings &preset);
partial_settings load_preset (catalog_store &store, std::string_view name);
[[nodiscard]] edit_change apply_preset (edit image, instance_id target,
                                        const partial_settings &preset);
std::vector<std::string> preset_names (catalog_store &store,
                                       std::string_view operation);

// the target keeps its own original, working space and output profile
struct edit_style
{
  valid_fragment fragment;
  revision_resources resources;
};

void save_style (catalog_store &store, std::string_view name,
                 const valid_fragment &fragment,
                 const revision_resources &resources = {});
edit_style load_style (catalog_store &store, std::string_view name);
bool remove_style (catalog_store &store, std::string_view name);
std::vector<std::string> style_names (catalog_store &store);
std::vector<version_info> freeze_style_targets (catalog_store &store,
                                                const browse_targets &targets);

struct style_change
{
  struct update
  {
    version_info before;
    revision_id after;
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
[[nodiscard]] std::optional<style_change>
apply_style (catalog_store &store, edit_events &events,
             std::span<const version_info> targets, const edit_style &style);
[[nodiscard]] bool undo_style (catalog_store &store, edit_events &events,
                               const style_change &change);
}
