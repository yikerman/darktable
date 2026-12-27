/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/ai/backend.hpp"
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

struct model
{
  std::string id, name, version, task, license, source, origin, arch;
  asset_manifest files;
  bool shadow_boost = false, match_gain = true;
  int input_size = 1024;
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
