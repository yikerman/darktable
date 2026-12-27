/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"
#include "catalog/revision.h"

namespace dt
{
enum class portable_originals
{
  reference,
  embed
};

struct portable_import
{
  version_id version;
  revision_id head;
  std::vector<source_id> missing;
};

namespace catalog_detail
{
// revision identities are local to the receiving catalog
std::map<revision_id, revision_id>
copy_references (catalog_write &tx, revision_resources &resources, bool embed,
                 catalog_change &change);
void rebind_layer (operation_values &params,
                   const std::map<revision_id, revision_id> &ids);
}

// source references identify content only. a document never directs the
// importer to open a file on the receiving machine.
void export_portable (const std::filesystem::path &path,
                      const revision_closure &document,
                      portable_originals originals);
// a photograph with its description and the facts of its original
void export_portable (const std::filesystem::path &path, catalog_store &store,
                      version_id version, portable_originals originals);
void export_portable (const std::filesystem::path &path, catalog_store &store,
                      const version_info &version,
                      portable_originals originals);

// always adds a version. definitions and camera facts that the catalog already
// has are kept
portable_import import_portable (catalog_store &store, edit_events &events,
                                 const std::filesystem::path &path);
}
