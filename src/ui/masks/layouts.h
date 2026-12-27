/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/masks/tree.hpp"

#include <filesystem>
#include <string_view>

namespace dt::masks
{
struct layout_node
{
  int parent;
  dt_masks_combine_t rule;
  float opacity;
  std::string name, note{};
  bool operator== (const layout_node &) const = default;
};
using layout = std::vector<layout_node>;
struct preset
{
  std::string id, name, description;
  layout nodes;
};
struct preset_library
{
  std::vector<preset> presets;
  std::map<std::string, std::vector<std::string>> notes;
  layout initial (std::string_view id) const;
};
preset_library parse_presets (std::string_view json);
preset_library load_presets (const std::filesystem::path &config = {});
layout groups (const edit &image, mask_id id);
std::string encode_layout (const layout &nodes);
layout decode_layout (const std::string &value);
enum class apply_mode
{
  add,
  replace,
  merge
};
row apply_layout (tree &edit, row target, const layout &nodes, apply_mode mode,
                  const std::string &name);
}
