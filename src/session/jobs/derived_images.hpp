/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/library.h"
#include "codecs/ai/restore.hpp"
#include "core/bound_target.h"
#include "core/encoded_image.h"
#include "runtime/hdr_alignment.h"
#include "session/session_store.h"

namespace dt
{
struct restore_settings
{
  ai::preferences ai;
  ai::restoration parameters{};
  bool raw = false;
  precision depth = precision::u16;
  int compression = 0;
  bool predictor = false;
  std::optional<bound_target> delivery{};
  std::string pattern{};
  std::set<std::string> hidden{};
  bool add_to_catalog = true, mark_output = true;
};
struct original_input
{
  version_info version;
  std::filesystem::path path;
  std::optional<save_snapshot> live{};
};
struct derived_result
{
  std::vector<std::filesystem::path> files;
  std::vector<version_id> imported;
};
std::vector<original_input>
capture_originals (catalog_store &store, std::span<const version_id> selection,
                   const document_session *live = nullptr);
derived_result
derive_images (catalog_store &store, std::span<const original_input> sources,
               const std::variant<hdr_settings, restore_settings> &settings,
               std::stop_token stop = {},
               const std::function<void (std::size_t, std::size_t)> &progress
               = {});
struct restoration_preview
{
  image_buffer before, after;
};
restoration_preview preview_restoration (catalog_store &store,
                                         const original_input &source,
                                         const restore_settings &settings,
                                         std::stop_token stop = {});
}
