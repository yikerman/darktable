/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/edit_action.h"

namespace dt::masks
{
// an occurrence identifies the referring edge, including repeated links
struct row
{
  mask_id id;
  std::optional<mask_id> parent{};
  std::size_t index = 0;
  bool operator== (const row &) const = default;
};
struct entry
{
  row at;
  int depth;
};
std::vector<entry> rows (const edit &image, std::optional<mask_id> root);
std::set<mask_id> unused (const edit &image);

class tree
{
public:
  tree (const edit &image, const instance &item, std::int64_t &last);
  set_masks change;
  const mask &read (mask_id id) const;
  mask &write (mask_id id);
  mask_group &group (mask_id id);
  mask_member &edge (row at);
  mask_id root ();
  mask_id create (mask form);
  row add (mask_id parent, mask_member member);
  row add (mask_id parent, mask form);
  void remove (row at);
  void combine (mask_id id, dt_masks_combine_t rule);
  row move (row at, int delta);
  row drop (row from, row to, bool inside);
  row wrap (std::vector<row> picks);
  row unlink (row at);

private:
  const edit &image;
  std::int64_t &last;
};
}
