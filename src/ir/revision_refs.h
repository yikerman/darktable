/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/source.h"
#include "ir/edit_order.h"

#include <set>

namespace dt
{
struct revision_resources
{
  std::map<revision_id, valid_edit> revisions;
  std::map<asset_id, pinned_asset> assets;
  // an empty value identifies an explicitly offline original
  std::map<source_id, std::optional<pinned_source>> originals;
};

struct revision_stage
{
  std::optional<revision_id> revision; // absent for the live root
  std::optional<instance_id>
      through; // inclusive, absent for the complete stack
  std::set<std::string_view>
      excluded{}; // registered names with static lifetime
  auto operator<=> (const revision_stage &) const = default;
};

struct stage_inputs
{
  std::set<mask_id> masks;
  std::set<instance_id> candidates;
  std::map<instance_id, revision_stage> layers{};
  std::optional<instance_id> suppress_mask{};
};

struct revision_closure
{
  valid_edit root;
  revision_resources resources;
  std::map<revision_stage, stage_inputs> inputs;
  std::vector<revision_stage> order; // dependencies before users
};

struct render_selection
{
  std::optional<instance_id> through{};
  std::optional<mask_id> plane{};
  bool use_output_profile = true;
  std::optional<instance_id> candidate{};
  std::optional<instance_id> mask_view{};
  std::optional<instance_id> suppress_mask{};
};

revision_closure resolve_authored (const valid_edit &root,
                                   const revision_resources &available);
// all that a fragment refers to
revision_resources resolve_fragment (const valid_fragment &parts,
                                     const revision_resources &available);
revision_resources resolve_preset (const partial_settings &preset,
                                   const revision_resources &available);
revision_closure resolve_render (const valid_edit &root,
                                 const revision_resources &available,
                                 render_selection selection = {});
}
