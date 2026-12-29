/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include "core/color_types.h"
#include "core/source.h"
#include "ops/spektrafilm/settings.h"
#include <algorithm>
#include <functional>
#include <map>
#include <stop_token>
#include <vector>
namespace dt::ops
{
namespace film
{
inline constexpr std::string_view signature = "SFP1";
inline bool
valid (std::span<const std::uint8_t> bytes)
{
  return bytes.size () >= 5 && std::ranges::starts_with (bytes, signature);
}
}
inline bool
spektrafilm_published (const pinned_asset &asset)
{
  return film::valid (asset.bytes ()) && asset.bytes ()[4] == 1;
}
namespace film
{
float match_white (const pinned_asset &asset, spektrafilm_settings p,
                   dt_colorspaces_color_profile_type_t working,
                   std::array<float, 3> rgb, bool scale);
using file_map = std::map<std::string, std::span<const std::uint8_t>>;
struct stock
{
  std::string id, name, path, target;
  bool paper, positive, bw;
  std::vector<float> times{};
  float spread = 20, tail = 200, weight = 0.03f;
  float
  development () const
  {
    return times.size () > 1 ? times[(times.size () - 1) / 2] : 0;
  }
};
struct table
{
  std::string id, file, scene_illuminant;
  bool reflectance;
  int tc_n;
  unsigned hash;
  bool half;
  size_t offset;
};
struct inventory
{
  std::vector<stock> stocks;
  std::vector<table> tables;
  std::string version, hash;
  const stock &negative (const spektrafilm_settings &) const;
  const stock *paper (const spektrafilm_settings &) const;
  const table &method (const spektrafilm_settings &) const;
};
file_map unpack (const pinned_asset &asset);
inventory inspect (const file_map &files);
pinned_asset pin (const std::filesystem::path &directory,
                  bool published = false);
std::optional<pinned_asset> installed (const std::filesystem::path &root,
                                       const std::string &preferred = {});
std::filesystem::path directory ();
struct installation
{
  pinned_asset file;
  bool printing;

  std::optional<asset_id>
  key (bool scan) const
  {
    return scan || printing ? std::optional (file.id ()) : std::nullopt;
  }
};
bool can_print (const file_map &files, const inventory &index);
std::optional<installation> default_pack (const std::string &preferred);
struct method_source
{
  std::string id;
  unsigned hash;
  std::filesystem::path directory{};
  bool published = false;
  std::optional<asset_id> pinned{};
};
std::vector<method_source>
installed_methods (const std::filesystem::path &root,
                   const std::string &preferred);
struct release
{
  std::string version, id, base;
  unsigned lut;
  struct file
  {
    std::string path, digest;
  };
  std::vector<file> files{};
};
release available (std::span<const std::uint8_t> manifest);
pinned_asset install (
    const std::filesystem::path &root, const release &pack,
    const std::function<std::vector<uint8_t> (const std::string &)> &read);
std::vector<std::uint8_t> download (const std::string &repository,
                                    const std::string &ref,
                                    const std::string &path,
                                    std::stop_token stop);

}
}
