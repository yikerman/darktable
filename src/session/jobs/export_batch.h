/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/activity.h"
#include "catalog/browse.h"
#include "catalog/catalog_handoff.h"
#include "catalog/library.h"
#include "catalog/variables.hpp"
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
  std::optional<double> scale{};
  std::string mask{};
  interpolation_filters filters{};
  bool high_quality = false, all_masks = false;
};

void validate_masks (const photo_delivery &delivery,
                     const export_output &output);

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

enum class size_unit
{
  pixels,
  cm,
  inch,
  scale
};

struct export_size
{
  size_unit unit = size_unit::pixels;
  double width = 0, height = 0;
  int dpi = 300;
  std::string factor = "1";
};

export_size convert_export_size (export_size size, size_unit unit);
void set_export_size (photo_delivery &delivery, const export_size &size);

enum class export_conflict
{
  unique,
  replace,
  newer,
  skip
};

enum class export_destination
{
  disk,
  web,
  latex,
  email,
  piwigo
};
inline constexpr std::array format_names{ "tiff", "png",  "jpeg", "ppm",
                                          "pfm",  "copy", "pdf",  "jxl",
                                          "heif", "webp", "exr",  "j2k",
                                          "avif", "xcf" };
inline constexpr std::array depth_names{ "u8",  "u10", "u12",
                                         "u16", "f16", "f32" };

struct export_settings
{
  export_output output{}; // path names the folder
  photo_delivery delivery{};
  std::string pattern = "{name}-{version}";
  std::set<std::string> metadata{};
  bool clipboard = false;
  export_size size{};
  export_destination destination = export_destination::disk;
  dt_color_target_t target{ DT_COLORSPACE_NONE, "", DT_INTENT_PERCEPTUAL, 1,
                            0 };
  std::string style{};
  paste_mode style_mode = paste_mode::overwrite;
  export_conflict conflict = export_conflict::unique;
  bool rating = false, gps = false, tags = false, hierarchy = false,
       synonyms = false, include_private = false;
  std::optional<bool> omit_hierarchy{};
  bool exif = false, iptc = false;
  std::multimap<std::string, std::string> formulas{};
  std::set<std::string> hidden{};
};

namespace labels
{
struct metadata_field
{
  std::string key, label;
  bool visible = true, is_private = false;
  bool operator== (const metadata_field &) const = default;
};
using field_list = std::vector<metadata_field>;
field_list parse_fields (const std::string &text);
void filter_metadata (const field_list &fields, export_settings &output);
}

std::string encode_export (export_settings settings);
export_settings decode_export (std::string_view json);

export_settings default_export (export_format format = export_format::jpeg);
export_metadata select_metadata (const export_settings &settings,
                                 const output_variables &facts);

export_output file_destination (const export_settings &settings,
                                const library_item &item,
                                const std::filesystem::path &original);

struct photo_export
{
  version_id version;
  valid_edit root;
  revision_resources resources;
  export_output output;
  std::optional<activity_time> changed{};
  std::shared_ptr<const output_variables> variables{};
};

struct photo_batch
{
  std::vector<photo_export> items;
  photo_delivery delivery;
  std::shared_ptr<render_dispatch> execution{};
  bool create_directories = false;
  bool unique = false;
  bool sidecars = false;
};

struct live_export
{
  version_id version;
  valid_edit root;
  revision_resources resources;
};

std::vector<photo_batch>
capture_exports (catalog_store &store, std::span<const version_id> ids,
                 std::span<const export_settings> settings,
                 const live_export *live = nullptr, bool sidecars = false,
                 std::stop_token stop = {});

struct batch_outcome
{
  version_id version;
  std::filesystem::path path;
  std::optional<file_result> file{}; // empty if canceled before publication
  std::optional<handoff_status> handoff{};
};

std::vector<batch_outcome>
run_exports (std::span<const photo_batch> batches, std::stop_token stop = {},
             const std::function<void (std::size_t, std::size_t)> &progress
             = {});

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
