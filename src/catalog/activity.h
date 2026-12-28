/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_source.h"

#include <chrono>
#include <span>

namespace dt
{
using activity_time = std::chrono::sys_time<std::chrono::milliseconds>;

// a log and not a description, so undoing an action does not rewrite it.
// no time means never, or before the catalog recorded it
struct photo_activity
{
  std::optional<activity_time> imported, changed, exported, printed;
  bool edited; // differs from the edit made at import
};

enum class delivery
{
  exported,
  printed
};

photo_activity read_activity (catalog_store &store, version_id version);
void record_delivery (catalog_store &store, edit_events &events,
                      std::span<const version_id> versions, delivery kind);
// the present edit becomes the one the photograph starts from
void mark_initial (catalog_write &tx, version_id version,
                   bool automatic = false);
}
