/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"
#include "catalog/map_regions.h"

namespace dt::geo
{
struct search_frame;
struct screen_point
{
  double x, y;
};
struct tile_id
{
  int zoom, x, y;
  auto operator<=> (const tile_id &) const = default;
};

struct tile
{
  tile_id id;
  screen_point corner;
  double side;
};

inline constexpr int marker_size = 128;

struct marker
{
  screen_point position;
  std::vector<version_id> versions; // displayed member first, then wheel order
  bool same_location = true;
};

struct viewport
{
  int width = 1, height = 1;
  point center{ 0, 0 };
  double zoom = 2;

  screen_point project (point p) const;
  point unproject (screen_point p) const;
  void pan (double dx, double dy);
  void zoom_at (screen_point anchor, double steps);
  void fit (std::span<const point> positions, bool frame_markers = false);
  void locate (point position, const search_frame &frame);
  std::vector<tile> tiles () const;
  std::optional<region> new_region (shape kind) const;
  std::vector<marker> markers (const photographs &photos, const edits &preview,
                               const browse_session *filter, int factor,
                               std::size_t minimum, std::size_t limit) const;
};

std::vector<std::size_t> region_counts (std::span<const saved_region> areas,
                                        const photographs &photos);
std::optional<region> move_region (region area, point center);
std::optional<region> resize_region (region area, double width, double height);
}
