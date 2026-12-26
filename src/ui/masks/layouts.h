/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/masks/tree.hpp"

namespace dt::masks
{
struct layout_node
{
  int parent;
  dt_masks_combine_t rule;
  float opacity;
  std::string name;
  bool operator== (const layout_node &) const = default;
};
using layout = std::vector<layout_node>;
layout groups (const edit &image, mask_id id);
std::string encode_layout (const layout &nodes);
layout decode_layout (const std::string &value);
enum class apply_mode
{
  add,
  replace,
  merge
};
void apply_layout (tree &edit, mask_id parent, const layout &nodes,
                   apply_mode mode, const std::string &name);
}
