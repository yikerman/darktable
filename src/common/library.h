/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/edit_style.h"
#include "common/file_ops.h"

namespace dt
{
struct photo_import
{
  std::filesystem::path location;
  edit defaults;
  metadata_fields metadata;
};

// perform file I/O and resolve creation defaults before taking the writer slot
photo_import prepare_import(const std::filesystem::path &file, std::stop_token stop = {});
std::vector<version_id> import_photos(catalog_store &store, edit_events &events,
                                      std::span<const photo_import> photos);

struct library_item
{
  version_info version;
  version_facts facts;
  metadata_fields source_metadata;
};

library_item read_item(catalog_store &store, version_id id);

// call at startup before admitting new file jobs. leave conflicts pending.
std::vector<file_intent> recover_file_ops(catalog_store &store, edit_events &events);
}
