/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/revision.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"

#include <array>

namespace dt::cases
{
inline version_id
layered_photo (catalog_store &store, edit_events &events,
               const std::filesystem::path &base,
               const std::filesystem::path &layer)
{
  write_chart (base);
  write_chart (layer, 1, false);
  const auto ids = import_photos (
      store, events,
      std::array{ prepare_import (base), prepare_import (layer) });
  const auto a = find_version (store, ids.at (0)).value ();
  const auto b = find_version (store, ids.at (1)).value ();
  revision_resources refs;
  refs.originals.try_emplace (b.source);
  edit overlay;
  overlay.source = b.source;
  overlay.stack = { { { 1 }, exposure_settings{ 1 } } };
  const auto paint = valid (std::move (overlay));
  const auto revision = save_revision (store, events, b, paint, refs).value ();
  refs.revisions.emplace (revision, paint);
  refs.originals.try_emplace (a.source);
  edit image;
  image.source = a.source;
  image.stack
      = { { { 4 }, overlay_settings{ { revision, instance_id{ 1 } } } } };
  save_revision (store, events, a, valid (std::move (image)), refs).value ();
  return a.id;
}
}
