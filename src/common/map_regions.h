/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/catalog_facts.h"

#include <stop_token>

namespace dt::geo
{
struct point
{
  double latitude, longitude;
  std::optional<double> elevation{};
  bool operator==(const point &) const = default;
};

struct observation
{
  std::optional<point> gps{};
  std::string capture_time{};
  bool operator==(const observation &) const = default;
};

enum class shape { ellipse, rectangle, polygon };

struct region
{
  std::string name;
  shape kind;
  // opposite corners for an ellipse or rectangle, an open ring for a polygon
  std::vector<point> vertices;
  bool operator==(const region &) const = default;
};

struct saved_region
{
  std::int64_t tag;
  region value;
};

std::string encode(point p);
point parse_point(std::string_view value);
bool contains(const region &area, point p);
std::string tag_name(const region &area);

using photographs = std::map<version_id, observation>;
using edits = std::map<version_id, facts_change::delta<observation>>;

photographs read_photos(catalog_store &store);
std::vector<saved_region> regions(catalog_store &store);
saved_region save_region(catalog_store &store, edit_events &events, region area,
                          const std::optional<saved_region> &previous = {});
void delete_region(catalog_store &store, edit_events &events, const saved_region &area);
facts_change apply(catalog_store &store, edit_events &events, const edits &changes, std::stop_token stop = {});
void index_import(catalog_write &tx, version_id version);
}
