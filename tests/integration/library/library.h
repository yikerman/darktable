/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/activity.h"
#include "catalog/library.h"
#include "tests/unit/support/profile.h"

namespace dt::cases::library
{
namespace fs = std::filesystem;
inline constexpr auto style = "half lift";

struct originals
{
  fs::path a, b, away;
  explicit originals (const profile &paths);
};

struct photograph
{
  version_info original;
  version_facts facts;
  version_id copy;
  float level;
};

struct album
{
  photograph a, b;
  pinned_asset plane;

  album (catalog_store &store, const originals &files);
  std::vector<version_id> copies () const;
  void expect (catalog_store &store, int stars_a, int stars_b,
               std::optional<int> exposure_a = {}) const;
  void offline (catalog_store &store, const originals &files) const;
  void delivered (catalog_store &store, const fs::path &folder,
                  bool first_available = true) const;
};
}
