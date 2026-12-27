/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/edit_style.h"

namespace dt
{
struct recipe_name
{
  std::string operation, name;
};

recipe_name inspect_recipe (const std::filesystem::path &file);
void export_recipe (const std::filesystem::path &file, catalog_store &store,
                    const recipe_name &recipe);
recipe_name
import_recipe (const std::filesystem::path &file, catalog_store &store,
               std::optional<std::string_view> expected_operation = {},
               std::optional<std::string_view> replace = {});
}
