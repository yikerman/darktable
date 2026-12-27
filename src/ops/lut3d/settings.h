/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/source.h"

#include <string>
#include <string_view>
#include <vector>

namespace dt::ops
{
struct lut3d_settings
{
  static constexpr auto name = "lut3d";
  enum class space
  {
    srgb,
    adobe,
    rec709,
    linear709,
    linear2020,
    prophoto
  };
  enum class method
  {
    tetrahedral,
    trilinear,
    pyramid
  };
  space colorspace = space::srgb;
  method interpolation = method::tetrahedral;
  std::optional<asset_id> cube{};
  int level = 0;
  std::string filepath{}, lutname{};
  bool operator== (const lut3d_settings &) const = default;
};

struct lut3d_table
{
  int level;
  pinned_asset cube;
  int out_of_range = 0;
  std::string name{};
  std::vector<std::string> names{};
};

bool lut3d_gmic ();
bool lut3d_supported (const std::filesystem::path &path);
lut3d_table read_lut3d (const std::filesystem::path &path,
                        std::string_view wanted = {});
void unpack_lut3d (const pinned_asset &asset, std::span<float> values);
}
