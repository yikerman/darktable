/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/catalog_source.h"
#include "common/revision_refs.h"

namespace dt
{
// validate stored revisions and retain any missing owned payloads in the same transaction
void store_resources(catalog_write &tx, const revision_resources &resources);

// insertion is independent of version visibility. referenced IDs must already
// name the same edits in this catalog, including on a portable import.
revision_id insert_revision(catalog_write &tx, std::shared_ptr<const edit> root,
                            const revision_resources &available);

// a stale or removed version returns no revision. the owner of a larger
// transaction publishes its own change only after the outer commit.
[[nodiscard]] std::optional<revision_id> save_revision(catalog_write &tx, const version_info &expected,
                                                       std::shared_ptr<const edit> root,
                                                       const revision_resources &available);
[[nodiscard]] std::optional<revision_id> save_revision(catalog_store &store, edit_events &events,
                                                       const version_info &expected,
                                                       std::shared_ptr<const edit> root,
                                                       const revision_resources &available);

// catalog-only transformations need the authored values even when originals are offline
revision_resources load_style_resources(catalog_store &store, std::int64_t style);
revision_closure load_owned_revision(catalog_store &store, revision_id id);

// freeze each source once for a single submission, including offline bindings
using original_bindings = decltype(revision_resources::originals);
revision_closure load_revision(catalog_store &store, revision_id id, original_bindings &originals);
revision_closure load_revision(catalog_store &store, revision_id id);
}
