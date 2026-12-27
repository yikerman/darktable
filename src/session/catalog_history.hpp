/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/edit_style.h"
#include "catalog/map_regions.h"
#include "catalog/retention.h"

namespace dt
{
class catalog_history
{
public:
  catalog_history (catalog_store &store, edit_events &events)
      : store (store), events (events)
  {
  }
  void record (facts_change change);
  void record (style_change change);
  void record (geo::region_change change);

  retained_work retained () const;
  void forget (std::span<const version_id> retired);
  bool
  can_undo () const
  {
    return cursor != 0;
  }
  bool
  can_redo () const
  {
    return cursor < entries.size ();
  }
  // a conflict leaves the cursor in place
  [[nodiscard]] bool undo ();
  [[nodiscard]] bool redo ();

private:
  using entry = std::variant<facts_change, style_change, geo::region_change>;
  void append (entry change);
  bool restore (const entry &item, bool forward);

  catalog_store &store;
  edit_events &events;
  std::vector<entry> entries;
  std::size_t cursor = 0;
};
}
