/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"
#include "core/geo.h"

#include <stop_token>

namespace dt::geo
{
struct observation
{
  std::optional<point> gps{};
  std::string capture_time{};
  bool operator== (const observation &) const = default;
};

enum class shape
{
  ellipse,
  rectangle,
  polygon
};

struct region
{
  std::string name;
  shape kind;
  // opposite corners for an ellipse or rectangle, an open ring for a polygon
  std::vector<point> vertices;
  bool operator== (const region &) const = default;
};

// a photograph is in a region while its position is. this is never stored
struct saved_region
{
  std::int64_t id;
  region value;
};

struct region_change
{
  std::int64_t id;
  std::optional<region> before, after;
};
[[nodiscard]] bool restore_region (catalog_store &store, edit_events &events,
                                   const region_change &change, bool forward);

region decode_region (std::string name, shape kind, std::string_view vertices);
bool contains (const region &area, point p);

using photographs = std::map<version_id, observation>;
using edits = std::map<version_id, facts_change::delta<observation>>;

photographs read_photos (catalog_store &store);
photographs read_photos (catalog_store &store,
                         std::span<const version_id> ids);
std::vector<version_id> photos_within (catalog_store &store,
                                       std::int64_t region);
std::vector<saved_region> regions (catalog_store &store);
saved_region save_region (catalog_store &store, edit_events &events,
                          region area,
                          const std::optional<saved_region> &previous = {});
void delete_region (catalog_store &store, edit_events &events,
                    const saved_region &area);
facts_change apply (catalog_store &store, edit_events &events,
                    const edits &changes, std::stop_token stop = {});
}
