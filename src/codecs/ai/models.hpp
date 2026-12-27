/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/ai/backend.hpp"
#include "core/color_types.h"
#include <functional>

namespace dt::ai
{
struct preferences
{
  bool enabled = false;
  std::filesystem::path folder, library{};
  std::string provider = "auto";
  int cuda = 0, migraphx = 0, dml = 0;
  std::map<std::string, std::string> active{};
};

enum class white_balance
{
  as_shot,
  daylight,
  none
};

struct raw_variant
{
  int tile = 0;
  white_balance balance = white_balance::as_shot;
  dt_colorspaces_color_profile_type_t primaries = DT_COLORSPACE_LIN_REC2020;
  float target_mean = .3f;
  bool match_gain = true, force_rggb = false, mirror_cropped = false;
};

struct model
{
  std::string id, name, version, task, license, source, origin, arch;
  asset_manifest files;
  bool shadow_boost = false;
  std::map<std::string, raw_variant> raw{};
  int input_size = 1024;
  raw_variant variant (const std::string &stem) const;
  bool available (std::string_view stem) const;
};

struct release
{
  std::string id, name, version, task, license, repository, tag;
  asset_id digest;
};

bool inference_available ();
bool archives_available ();
std::string digest (asset_id id);
std::vector<model> installed (const std::filesystem::path &folder);
model active_model (const preferences &settings, const std::string &task);
void verify (const model &m);
void remove (const model &m);
model install (const std::filesystem::path &folder,
               const std::filesystem::path &source, std::stop_token stop = {});
using fetch
    = std::function<pinned_asset (const std::string &, std::stop_token)>;
pinned_asset download (const std::string &url, std::stop_token stop);
std::vector<release> check_updates (const std::string &repository,
                                    const fetch &read = download,
                                    std::stop_token stop = {});
model install (const std::filesystem::path &folder, const release &item,
               const fetch &read = download, std::stop_token stop = {});

struct inference
{
  model package;
  runtime engine;
  inference_provider provider;
  inference (const preferences &settings, const std::string &task);
  session open (const std::string &stem, bool cpu = false) const;
};
}
