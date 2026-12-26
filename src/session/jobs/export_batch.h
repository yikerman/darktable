/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"
#include "catalog/catalog_handoff.h"
#include "catalog/library.h"
#include "session/edited_export.h"

namespace dt
{
struct handoff_destination
{
  std::string id;
  bool deduplicates;
  // undelivered means the receiver confirms no effect for the entire key.
  // errors after acceptance and absent receipts are unknown.
  std::function<handoff_status (const handoff_request &, std::stop_token)>
      submit;
};

// perform on a thread owning this catalog connection. no transaction crosses
// the submission.
handoff_status deliver_handoff (catalog_store &store,
                                const handoff_request &request,
                                const handoff_destination &destination,
                                std::stop_token stop = {});
handoff_status retry_handoff (catalog_store &store, std::string_view key,
                              const handoff_destination &destination,
                              std::stop_token stop = {});

struct batch_item
{
  version_id version;
  pinned_export submission;
};

struct export_batch
{
  std::uint64_t generation;
  std::vector<batch_item> items;
};

// full-photo delivery freezes the edit and originals before queuing. the
// worker resolves crop, orientation and size against one decoded input at a
// time.
struct photo_delivery
{
  std::optional<bound_target> profile{};
  precision depth = precision::u16;
  dither dithering = dither::none;
  std::optional<mask_id> plane{};
  int max_width = 0, max_height = 0;
  bool upscale = false;
};

// size, purpose and camera facts for one decoded original
render_options delivery_options (const photo_delivery &delivery,
                                 const edit &image,
                                 const decoded_image &original,
                                 color_model model);

struct export_format_info
{
  export_format format;
  const char *name, *extension;
  std::vector<precision> depths; // preferred first
  bool opaque = false;
  // containers that cannot describe an arbitrary output space
  std::optional<dt_color_target_t> profile{};
};

std::span<const export_format_info> export_formats ();

struct export_settings
{
  export_output output{}; // path names the folder
  photo_delivery delivery{};
  std::string pattern = "{name}-{version}";
  std::set<std::string> metadata{};
  bool clipboard = false;
};

export_output file_destination (const export_settings &settings,
                                const library_item &item,
                                const std::filesystem::path &original);

struct photo_export
{
  version_id version;
  valid_edit root;
  revision_resources resources;
  export_output output;
};

struct photo_batch
{
  std::vector<photo_export> items;
  photo_delivery delivery;
  std::shared_ptr<render_dispatch> execution{};
  bool create_directories = false;
};

struct batch_outcome
{
  version_id version;
  std::filesystem::path path;
  std::optional<file_result> file{}; // empty if canceled before publication
  std::optional<handoff_status> handoff{};
};

export_batch
capture_batch (const browse_targets &targets,
               const std::function<pinned_export (version_id)> &pin);

using file_handoff = std::function<handoff_status (
    const batch_item &, const file_result &, std::stop_token)>;
std::vector<batch_outcome> run_batch (const export_batch &batch,
                                      std::stop_token stop = {},
                                      const file_handoff &after_file = {});
std::vector<batch_outcome> run_batch (const photo_batch &batch,
                                      std::stop_token stop = {},
                                      const file_handoff &after_file = {});
}
