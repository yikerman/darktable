/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/keywords.h"
#include "codecs/camera_facts.h"
#include "codecs/geotags.h"
#include "codecs/input.h"
#include "core/work_queue.h"
#include "ops/spektrafilm/pack.h"
#include "runtime/photo.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <glib/gi18n.h>

namespace dt
{
operation_asset
film_asset (const ops::film::installation &pack)
{
  return { ops::spektrafilm_settings::name, "pack", pack.file,
           pack.printing ? "" : "scan_film" };
}

void
check_default_profile (const initial_recipe &recipe, const input_facts &source)
{
  if (!input_profile_fits (recipe.root, source, recipe.resources.assets))
    throw std::invalid_argument (
        _ ("the profile does not fit this photograph"));
}

deferred_defaults
defaults_for (input_facts source)
{
  return { [source = std::move (source)] (const initial_recipe &recipe)
             { check_default_profile (recipe, source); } };
}

void
import_assets::prepare (prepared_defaults &prepared, const valid_edit &basic,
                        const metadata_fields &facts, source_geometry original)
{
  auto &pending = std::get<deferred_defaults> (prepared);
  const auto installed = [&] () -> const std::optional<operation_asset> &
    {
      if (!searched)
        {
          auto preferred = store ? saved_settings (*store, "workflow")["asset"]
                                 : std::string{};
          if (auto file = ops::film::default_pack (preferred))
            captured = film_asset (*file);
          searched = true;
        }
      return captured;
    };
  if (!store)
    {
      pending.fallback = installed ();
      return;
    }
  auto recipe
      = catalog_detail::apply_defaults (*store, basic, facts, original);
  pending.check_input (recipe);
  for (auto &[id, file] : recipe.resources.assets)
    file = shared.try_emplace (id, file).first->second;
  if (recipe.unbound (ops::spektrafilm_settings::name, "pack"))
    if (const auto &asset = installed ())
      recipe.supply (*asset);
  prepared = std::move (recipe);
}

void
set_output (photo_import &photo, dt_colorspaces_color_profile_type_t type)
{
  const auto assign = [type] (valid_edit &root)
    {
      edit next = *root;
      next.output.type = type;
      next.output.peak = bind_target (next.output).settings.peak;
      root = checked (validate_order (std::move (next)));
    };
  assign (photo.defaults);
  if (auto *recipe = std::get_if<initial_recipe> (&photo.prepared))
    assign (recipe->root);
}

import_file
read_import_file (const std::filesystem::path &file, std::stop_token stop)
{
  check_canceled (stop);
  const auto path = catalog_detail::location (file);
  if (!std::filesystem::is_regular_file (path))
    throw std::invalid_argument ("expected an original file");
  const auto modified = std::chrono::file_clock::to_sys (
      std::chrono::floor<std::chrono::seconds> (
          std::filesystem::last_write_time (path)));
  const auto bytes = pinned_source::read (path);
  if (!bytes)
    throw std::invalid_argument ("unavailable original");
  check_canceled (stop);
  return { path, *bytes, std::format ("{:%FT%TZ}", modified) };
}

photo_import
prepare_import (const std::filesystem::path &file, std::stop_token stop,
                import_rating rating)
{
  return prepare_import (read_import_file (file, stop), stop, rating);
}

photo_import
prepare_import (const import_file &file, std::stop_token stop,
                import_rating rating, import_assets *assets)
{
  auto photo = inspect_import (file, stop, rating);
  import_assets local;
  (assets ? *assets : local)
      .prepare (photo.prepared, photo.defaults, photo.metadata);
  check_canceled (stop);
  return photo;
}

photo_import
inspect_import (const import_file &file, std::stop_token stop,
                import_rating rating)
{
  check_canceled (stop);
  if (rating.initial < 0 || rating.initial > 5)
    throw std::invalid_argument (_ ("invalid initial rating"));
  auto decoded = decode_source (file.source);
  check_canceled (stop);
  photo_import photo{ file.path, initial_edit (decoded),
                      std::move (decoded.metadata) };
  const auto &facts = decoded.facts;
  auto &fields = photo.metadata;
  auto embedded = geo::read_fields (file.source.bytes ());
  for (auto &[key, value] : embedded.metadata)
    fields[key] = std::move (value);
  if (fields.contains ("artist"))
    fields.try_emplace ("creator", fields.at ("artist"));
  if (fields.contains ("copyright"))
    fields.try_emplace ("rights", fields.at ("copyright"));
  for (const auto color : embedded.labels)
    photo.initial.labels.emplace (color, true);
  // identical bytes at different locations may have different file times
  if (!fields.contains ("capture_time"))
    photo.initial.metadata["capture_time"] = file.modified;
  const int stars = rating.ignore_exif
                        ? rating.initial
                        : embedded.rating.value_or (rating.initial);
  photo.initial.rating = std::max (0, stars);
  photo.initial.rejected = stars == -1;
  for (const auto &tag : embedded.tags)
    if (valid_tag_name (tag) && !internal_tag (tag))
      photo.initial.tags.emplace (tag, true);
  apply_camera_identity (fields, facts);
  const auto shown = photo_bounds (*photo.defaults, decoded);
  fields["width"] = std::to_string (shown.width);
  fields["height"] = std::to_string (shown.height);
  fields["full_width"] = std::to_string (facts.full.width);
  fields["full_height"] = std::to_string (facts.full.height);
  fields["exif_orientation"] = std::to_string (facts.exif_orientation);
  fields["monochrome"] = facts.kind () == input_kind::monochrome ? "1" : "0";
  if (facts.raw ())
    {
      fields["kind"] = "raw";
      fields["active_x"] = std::to_string (facts.active.x);
      fields["active_y"] = std::to_string (facts.active.y);
      fields["active_width"] = std::to_string (facts.active.width);
      fields["active_height"] = std::to_string (facts.active.height);
      fields["fuji_rotation_pos"] = std::to_string (facts.fuji_rotation_pos);
      fields["baseline_exposure"] = fact_text (facts.baseline_exposure);
    }
  else if (facts.decoder == image_decoder::pfm
           || facts.decoder == image_decoder::rgbe
           || facts.decoder == image_decoder::exr
           || (facts.cicp
               && dt_colorspaces_hdr_transfer (*facts.cicp) != DT_HDR_NONE))
    fields["kind"] = "hdr";
  else
    fields.emplace ("kind", "standard");
  photo.prepared = defaults_for (std::move (decoded.facts));
  return photo;
}
}
