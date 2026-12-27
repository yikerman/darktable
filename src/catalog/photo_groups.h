/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"

namespace dt
{
namespace catalog_detail
{
std::set<version_id> group_members (catalog_store &store, std::int64_t group);
facts_change remove_versions (catalog_write &tx,
                              std::span<const version_id> targets);
}
// every photograph of the library belongs to one group, its own when it is
// alone. a group keeps its identity while it has members, whoever leads it.

// the first selection starts its own group unless an expanded group was
// supplied
facts_change group_selection (catalog_store &store, edit_events &events,
                              std::span<const version_id> targets,
                              std::optional<version_id> expanded = {});
bool grouped (catalog_store &store, version_id id);
// all join the group of the first target
facts_change group_versions (catalog_store &store, edit_events &events,
                             std::span<const version_id> targets);
// each target gets a group of its own
facts_change ungroup_versions (catalog_store &store, edit_events &events,
                               std::span<const version_id> targets);
facts_change lead_group (catalog_store &store, edit_events &events,
                         version_id leader);

// place the targets in this order before another photograph, or at the end.
// the custom order is ORDER BY versions.sequence
facts_change move_versions (catalog_store &store, edit_events &events,
                            std::span<const version_id> targets,
                            std::optional<version_id> before);

// leaves the originals and their files alone. undoable until maintenance
facts_change remove_versions (catalog_store &store, edit_events &events,
                              std::span<const version_id> targets);
// the copies are the places of the result
facts_change duplicate_versions (catalog_store &store, edit_events &events,
                                 std::span<const version_id> targets,
                                 bool copy_edit = true);
}
