/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_source.h"

namespace dt::catalog_detail
{
std::filesystem::path location (const std::filesystem::path &path);
bool reserved (catalog_write &tx, const std::filesystem::path &path);
catalog_change affected (catalog_write &tx, source_id source);

// a key of the custom order strictly between two others. it never equals the
// key an imported photograph starts with
std::string order_key (std::string_view previous, std::string_view next);

struct version_record
{
  version_info version;
  std::optional<revision_id> initial{};
};
std::optional<version_record> read_version (catalog_store &store,
                                            version_id id);
void restore_initial (catalog_write &tx, version_id id,
                      std::optional<revision_id> initial);

version_id duplicate (catalog_write &tx, version_id id, bool copy_edit);
bool remove (catalog_write &tx, version_id id);
version_id bind_source (catalog_write &tx, source_id source,
                        const std::filesystem::path &location,
                        catalog_change &notice);
}
