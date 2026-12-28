/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"
#include "core/variables.h"

namespace dt
{
struct tag_options
{
  bool omit_hierarchy = false, include_private = false, synonyms = false;
  // thumbnails may show private categories without exporting them
  bool local_categories = false;
  bool operator== (const tag_options &) const = default;
};

output_variables capture_variables (catalog_store &store, version_id id,
                                    tag_options options = {});

version_id next_image_id (catalog_store &store);

output_variables
capture_output_variables (catalog_store &store, version_id id,
                          tag_options options = {}, bool gps = false,
                          const std::set<std::string> &hidden = {});
}
