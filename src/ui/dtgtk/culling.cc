/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/culling.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>

namespace dt
{
void
tile_view::move (double dx, double dy, int width, int height)
{
  const double mx = width * (zoom - 1) / 2, my = height * (zoom - 1) / 2;
  x = std::clamp (x + dx, -mx, mx);
  y = std::clamp (y + dy, -my, my);
}

void
tile_view::scale (double change, double u, double v, int width, int height,
                  double maximum)
{
  const double old = zoom;
  zoom = std::clamp (zoom + change, 1., std::max (1., maximum));
  move ((x - u * width) * (zoom / old - 1),
        (y - v * height) * (zoom / old - 1), width, height);
}

browse_page
comparison_page (const browse_session &browse, board_view view, int delta)
{
  const auto size
      = view.restricted ? browse.selection ().size () : browse.size ();
  if (!size)
    return browse.page (0, 0);
  const auto count = std::min (size, std::size_t (view.size));
  const auto first = view.first ? browse.position (*view.first) : std::nullopt;
  const auto offset = first.value_or (*browse.position (*browse.anchor ()));
  const auto start = [&] (std::ptrdiff_t index)
    { return std::clamp<std::ptrdiff_t> (index + delta, 0, size - count); };
  if (!view.restricted)
    return browse.page (start (offset), count);

  // the current row can lie in a gap after switching to the selection
  const auto ids = browse.freeze (false, false).versions;
  const auto position = [&] (version_id id) { return *browse.position (id); };
  const auto i = delta < 0
                     ? std::ranges::upper_bound (ids, offset, {}, position)
                           - ids.begin () - 1
                     : std::ranges::lower_bound (ids, offset, {}, position)
                           - ids.begin ();
  const auto window = std::span (ids).subspan (start (i), count);
  browse_page page{ browse.generation (), position (window.front ()), {} };
  page.rows.reserve (count);
  for (const auto id : window)
    {
      auto row = browse.page (position (id), 1);
      page.rows.push_back (std::move (row.rows.front ()));
    }
  return page;
}

std::vector<tile_placement>
pack_comparison (std::span<const double> aspects, int width, int height)
{
  if (aspects.empty ())
    return {};
  if (aspects.size () == 1)
    {
      const auto aspect = aspects.front ();
      const double h = std::min (double (height), width / aspect);
      const double w = h * aspect;
      const double x = .5 * (width - w), y = .5 * (height - h);
      return { { int (std::round (x)), int (std::round (y)),
                 std::max (1, int (std::round (x + w) - std::round (x))),
                 std::max (1, int (std::round (y + h) - std::round (y))) } };
    }

  constexpr int spacing = 1;
  constexpr int nominal_edge = 100;
  std::vector<tile_placement> tiles (aspects.size ());
  int tallest = 0, average_width = 0;
  // equal nominal area keeps a portrait from being dwarfed by a panorama
  for (std::size_t i = 0; i < aspects.size (); ++i)
    {
      const auto root = std::sqrt (float (aspects[i]));
      auto &tile = tiles[i];
      tile.width = std::max (1, int (root * nominal_edge));
      tile.height = std::max (1, int (nominal_edge / root));
      tallest = std::max (tallest, tile.height);
      average_width
          = int (average_width + (tile.width - average_width) / float (i + 1));
    }

  struct stack
  {
    std::vector<std::size_t> images;
    int width = 0, height = 0;
  };
  std::vector<stack> stacks;
  for (std::size_t i = 0; i < tiles.size (); ++i)
    {
      const int h = tiles[i].height;
      auto recent_first = stacks | std::views::reverse;
      const auto fit = std::ranges::find_if (
          recent_first,
          [=] (const stack &s) { return s.height + spacing + h < tallest; });
      if (fit == recent_first.end ())
        stacks.push_back ({ .images = { i }, .height = h });
      else
        {
          fit->images.push_back (i);
          fit->height += spacing + h;
        }
    }

  int combined_width = 0;
  for (auto &s : stacks)
    {
      const float equal_height = tallest / float (s.height);
      s.height = -spacing;
      for (const auto i : s.images)
        {
          auto &tile = tiles[i];
          const float limit = stacks.size () == 2
                                  ? 1.2f
                                  : 2 * average_width / float (tile.width);
          const float factor = std::min (equal_height, limit);
          tile.width = std::max (1, int (tile.width * factor));
          tile.height = std::max (1, int (tile.height * factor));
          s.width = std::max (s.width, tile.width);
          s.height += tile.height + spacing;
        }
      combined_width += s.width + spacing;
    }
  combined_width -= spacing;

  const float screen_aspect = width / float (height);
  const auto deviation = [screen_aspect] (float w, float h)
    {
      const float aspect = w / h;
      return std::max (aspect / screen_aspect, screen_aspect / aspect);
    };
  const auto planned_deviation = [&] (std::size_t n)
    { return deviation (combined_width / float (n), n * tallest); };
  std::size_t row_count = 1;
  while (row_count < stacks.size ()
         && planned_deviation (row_count + 1) < planned_deviation (row_count))
    ++row_count;
  const int row_limit = combined_width / row_count;

  struct row
  {
    std::size_t first, count = 0;
    int width = 0, height = 0;
  };
  std::vector<row> rows{ { .first = 0 } };
  // the running row and frame extents include their trailing gutter
  int total_width = 0, total_height = 0, y = 0;
  for (std::size_t i = 0; i < stacks.size (); ++i)
    {
      const auto &s = stacks[i];
      const auto &current = rows.back ();
      const int end = current.width + s.width;
      // allow an overhang and compare both placements for the last stack
      if (current.width + .4 * s.width > row_limit
          && (i + 1 < stacks.size ()
              || deviation (std::max (total_width, s.width),
                            total_height + s.height)
                     <= deviation (std::max (total_width, end),
                                   std::max (total_height, y + s.height))))
        {
          y += current.height;
          rows.push_back ({ .first = i });
        }
      auto &r = rows.back ();
      ++r.count;
      r.width += s.width + spacing;
      r.height = std::max (r.height, s.height + spacing);
      total_width = std::max (total_width, r.width);
      total_height = y + r.height;
    }
  total_width -= spacing;
  total_height -= spacing;

  const float factor
      = std::min (width / float (total_width), height / float (total_height));
  const int xoff = (width - total_width * factor) / 2;
  const int yoff = (height - total_height * factor) / 2;
  y = 0;
  for (const auto &r : rows)
    {
      int x = (total_width + spacing - r.width) / 2;
      for (const auto &s : std::span (stacks).subspan (r.first, r.count))
        {
          int top = y + (r.height - spacing - s.height) / 2;
          for (const auto i : s.images)
            {
              auto &tile = tiles[i];
              tile.x = int (xoff + (x + (s.width - tile.width) / 2) * factor);
              tile.y = int (yoff + top * factor);
              top += tile.height + spacing;
              tile.width = std::max (1, int (tile.width * factor));
              tile.height = std::max (1, int (tile.height * factor));
            }
          x += s.width + spacing;
        }
      y += r.height;
    }
  return tiles;
}
}
