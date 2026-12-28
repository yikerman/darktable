/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/keywords.h"
#include "codecs/geotags.h"
#include "codecs/input.h"
#include "core/work_queue.h"
#include "runtime/photo.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <glib/gi18n.h>

namespace dt
{
void
set_output (photo_import &photo, dt_colorspaces_color_profile_type_t type)
{
  edit next = *photo.defaults;
  next.output.type = type;
  next.output.peak = bind_target (next.output).settings.peak;
  photo.defaults = checked (validate_order (std::move (next)));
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
  // camera rules can match either complete pair, even when the decoder uses a
  // canonical name
  if ((!facts.make.empty () && fields.contains ("make")
       && fields.at ("make") != facts.make)
      || (!facts.model.empty () && fields.contains ("model")
          && fields.at ("model") != facts.model))
    for (const auto *key : { "make", "model" })
      if (const auto i = fields.find (key); i != fields.end ())
        fields[std::string ("exif_") + key] = i->second;
  if (!facts.make.empty ())
    fields["make"] = facts.make;
  if (!facts.model.empty ())
    fields["model"] = facts.model;
  const auto shown = photo_bounds (*photo.defaults, decoded);
  fields["width"] = std::to_string (shown.width);
  fields["height"] = std::to_string (shown.height);
  fields["full_width"] = std::to_string (facts.full.width);
  fields["full_height"] = std::to_string (facts.full.height);
  fields["monochrome"] = facts.kind () == input_kind::monochrome ? "1" : "0";
  if (facts.raw ())
    {
      fields["kind"] = "raw";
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
  return photo;
}
}
