/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/library.h"

namespace dt
{
struct import_rating
{
  int initial = 1;
  bool ignore_exif = false;
};

// keep the bytes for one candidate until deciding whether to decode it
struct import_file
{
  std::filesystem::path path;
  pinned_source source;
  std::string modified;
};

namespace ops::film
{
struct installation;
}
operation_asset film_asset (const ops::film::installation &pack);

deferred_defaults defaults_for (input_facts source);
void check_default_profile (const initial_recipe &recipe,
                            const input_facts &source);

// pin the installed default at most once and share preset bytes across the
// batch
struct import_assets
{
  catalog_store *store = nullptr;
  std::optional<operation_asset> captured{};
  bool searched = false;
  std::map<asset_id, pinned_asset> shared{};
  void prepare (prepared_defaults &prepared, const valid_edit &basic,
                const metadata_fields &facts, source_geometry original = {});
};

import_file read_import_file (const std::filesystem::path &file,
                              std::stop_token stop = {});
photo_import inspect_import (const import_file &file, std::stop_token stop,
                             import_rating rating = {});
photo_import prepare_import (const import_file &file,
                             std::stop_token stop = {},
                             import_rating rating = {},
                             import_assets *assets = nullptr);

photo_import prepare_import (const std::filesystem::path &file,
                             std::stop_token stop = {},
                             import_rating rating = {});
// the color space for exports of a new photograph
void set_output (photo_import &photo,
                 dt_colorspaces_color_profile_type_t type);
}
