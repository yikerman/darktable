/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"

namespace dt
{
enum class board_layout
{
  zoomable,
  grid,
  fixed,
  dynamic,
  preview
};

struct board_view
{
  board_layout layout = board_layout::grid;
  int size = 5;
  bool restricted = false;
  bool detect = false;
  bool follow = false;
  // a full preview can activate a different photograph over this page
  std::optional<version_id> first{};
  bool operator== (const board_view &) const = default;
  bool
  comparing () const
  {
    return layout >= board_layout::fixed;
  }
};

struct tile_view
{
  double zoom = 1, x = 0, y = 0;
  void move (double dx, double dy, int width, int height);
  void scale (double change, double u, double v, int width, int height,
              double maximum);
};

browse_page comparison_page (const browse_session &browse, board_view view,
                             int delta = 0);
struct tile_placement
{
  int x, y, width, height;
};
std::vector<tile_placement> pack_comparison (std::span<const double> aspects,
                                             int width, int height);
}
